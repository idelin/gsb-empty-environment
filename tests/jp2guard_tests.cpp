#include "jp2guard/jp2guard.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void appendU8(Bytes& bytes, std::uint8_t value) {
    bytes.push_back(value);
}

void appendU16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
    bytes.push_back(static_cast<std::uint8_t>(value));
}

void appendU32(Bytes& bytes, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        bytes.push_back(static_cast<std::uint8_t>(value >> static_cast<unsigned>(shift)));
    }
}

void appendU64(Bytes& bytes, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        bytes.push_back(static_cast<std::uint8_t>(value >> static_cast<unsigned>(shift)));
    }
}

void appendType(Bytes& bytes, const char* type) {
    for (int i = 0; i < 4; ++i) {
        bytes.push_back(static_cast<std::uint8_t>(type[i]));
    }
}

Bytes makeBox(const char* type, const Bytes& content, std::size_t extraLength = 0) {
    Bytes box;
    appendU32(box, static_cast<std::uint32_t>(8U + content.size() + extraLength));
    appendType(box, type);
    box.insert(box.end(), content.begin(), content.end());
    return box;
}

Bytes makeExtendedBox(const char* type, const Bytes& content) {
    Bytes box;
    appendU32(box, 1);
    appendType(box, type);
    appendU64(box, static_cast<std::uint64_t>(16U + content.size()));
    box.insert(box.end(), content.begin(), content.end());
    return box;
}

Bytes makeSignature() {
    Bytes content;
    appendU32(content, 0x0D0A870AU);
    return makeBox("jP  ", content);
}

Bytes makeFtyp(const char* major = "jp2 ", const std::vector<const char*>& compatible = {"jp2 "}) {
    Bytes content;
    appendType(content, major);
    appendU32(content, 0);
    for (const char* brand : compatible) {
        appendType(content, brand);
    }
    return makeBox("ftyp", content);
}

Bytes makeIhdr(std::uint32_t width, std::uint32_t height, std::uint16_t components) {
    Bytes content;
    appendU32(content, height);
    appendU32(content, width);
    appendU16(content, components);
    appendU8(content, 7);
    appendU8(content, 7);
    appendU8(content, 0);
    appendU8(content, 0);
    return makeBox("ihdr", content);
}

struct ComponentSpec {
    std::uint8_t ssiz = 0;
    std::uint8_t xr = 1;
    std::uint8_t yr = 1;
};

struct Geometry {
    std::uint32_t width = 64;
    std::uint32_t height = 64;
    std::uint32_t xOrigin = 0;
    std::uint32_t yOrigin = 0;
    std::uint32_t tileWidth = 64;
    std::uint32_t tileHeight = 64;
    std::uint32_t tileXOrigin = 0;
    std::uint32_t tileYOrigin = 0;
    std::vector<ComponentSpec> components = {ComponentSpec{}};
};

struct TilePartSpec {
    std::uint16_t tileIndex = 0;
    std::uint8_t tilePartIndex = 0;
    std::uint8_t totalParts = 1;
    Bytes data = {0, 1, 2, 3};
    bool overridePsot = false;
    std::uint32_t psot = 0;
};

Bytes makeSegment(std::uint16_t marker, const Bytes& payload) {
    Bytes segment;
    appendU16(segment, marker);
    appendU16(segment, static_cast<std::uint16_t>(2U + payload.size()));
    segment.insert(segment.end(), payload.begin(), payload.end());
    return segment;
}

Bytes makeSiz(const Geometry& geometry) {
    Bytes payload;
    appendU16(payload, 0);
    appendU32(payload, geometry.width);
    appendU32(payload, geometry.height);
    appendU32(payload, geometry.xOrigin);
    appendU32(payload, geometry.yOrigin);
    appendU32(payload, geometry.tileWidth);
    appendU32(payload, geometry.tileHeight);
    appendU32(payload, geometry.tileXOrigin);
    appendU32(payload, geometry.tileYOrigin);
    appendU16(payload, static_cast<std::uint16_t>(geometry.components.size()));
    for (const ComponentSpec& component : geometry.components) {
        appendU8(payload, component.ssiz);
        appendU8(payload, component.xr);
        appendU8(payload, component.yr);
    }
    return makeSegment(0xFF51, payload);
}

Bytes makeCod(std::uint8_t decomposition = 0, std::uint8_t transform = 1) {
    Bytes payload;
    appendU8(payload, 0);
    appendU8(payload, 0);
    appendU16(payload, 1);
    appendU8(payload, 0);
    appendU8(payload, decomposition);
    appendU8(payload, 4);
    appendU8(payload, 4);
    appendU8(payload, 0);
    appendU8(payload, transform);
    return makeSegment(0xFF52, payload);
}

Bytes makeQcd(std::uint8_t decomposition = 0, std::uint8_t style = 0) {
    Bytes payload;
    appendU8(payload, static_cast<std::uint8_t>((2U << 5U) | style));
    const std::size_t subbands = 3U * decomposition + 1U;
    for (std::size_t i = 0; i < subbands; ++i) {
        if (style == 0) {
            appendU8(payload, static_cast<std::uint8_t>(0x40U + i));
        } else {
            appendU16(payload, static_cast<std::uint16_t>(0x4000U + i));
        }
    }
    return makeSegment(0xFF5C, payload);
}

Bytes makeTilePart(const TilePartSpec& spec) {
    const std::uint32_t psot = spec.overridePsot
                                   ? spec.psot
                                   : static_cast<std::uint32_t>(14U + spec.data.size());
    Bytes tilePart;
    appendU16(tilePart, 0xFF90);
    appendU16(tilePart, 10);
    appendU16(tilePart, spec.tileIndex);
    appendU32(tilePart, psot);
    appendU8(tilePart, spec.tilePartIndex);
    appendU8(tilePart, spec.totalParts);
    appendU16(tilePart, 0xFF93);
    tilePart.insert(tilePart.end(), spec.data.begin(), spec.data.end());
    return tilePart;
}

Bytes makeDefaultTlm(std::uint16_t tileIndex, std::uint16_t partLength, bool twoByteIndex = false) {
    Bytes payload;
    appendU8(payload, 0);
    appendU8(payload, twoByteIndex ? 0x01U : 0x00U);
    if (twoByteIndex) {
        appendU16(payload, tileIndex);
    } else {
        appendU8(payload, static_cast<std::uint8_t>(tileIndex));
    }
    appendU16(payload, partLength);
    return payload;
}

Bytes makeWideTlm(std::uint16_t tileIndex, std::uint32_t partLength) {
    Bytes payload;
    appendU8(payload, 0);
    appendU8(payload, 0x41U);
    appendU16(payload, tileIndex);
    appendU32(payload, partLength);
    return payload;
}

Bytes makeCodestream(const Geometry& geometry,
                     const std::vector<TilePartSpec>& tileParts,
                     std::uint8_t decomposition = 0,
                     std::uint8_t transform = 1,
                     bool includeTlm = false,
                     const Bytes& tlmPayload = Bytes()) {
    Bytes bytes;
    appendU16(bytes, 0xFF4F);
    const Bytes siz = makeSiz(geometry);
    bytes.insert(bytes.end(), siz.begin(), siz.end());
    const Bytes cod = makeCod(decomposition, transform);
    bytes.insert(bytes.end(), cod.begin(), cod.end());
    const Bytes qcd = makeQcd(decomposition);
    bytes.insert(bytes.end(), qcd.begin(), qcd.end());
    if (includeTlm) {
        Bytes segment = makeSegment(0xFF55, tlmPayload);
        bytes.insert(bytes.end(), segment.begin(), segment.end());
    }
    for (const TilePartSpec& part : tileParts) {
        const Bytes tilePart = makeTilePart(part);
        bytes.insert(bytes.end(), tilePart.begin(), tilePart.end());
    }
    appendU16(bytes, 0xFFD9);
    return bytes;
}

Bytes makeJp2(const Bytes& codestream,
              const char* majorBrand = "jp2 ",
              const std::vector<const char*>& compatibleBrands = {"jp2 "}) {
    Bytes file = makeSignature();
    const Bytes ftyp = makeFtyp(majorBrand, compatibleBrands);
    file.insert(file.end(), ftyp.begin(), ftyp.end());
    const Bytes headerChild = makeIhdr(64, 64, 1);
    const Bytes jp2h = makeBox("jp2h", headerChild);
    file.insert(file.end(), jp2h.begin(), jp2h.end());
    const Bytes jp2c = makeBox("jp2c", codestream);
    file.insert(file.end(), jp2c.begin(), jp2c.end());
    return file;
}

std::size_t findType(const Bytes& bytes, const char* type, std::size_t start = 0) {
    for (std::size_t i = start; i + 4 <= bytes.size(); ++i) {
        if (bytes[i] == static_cast<std::uint8_t>(type[0]) &&
            bytes[i + 1] == static_cast<std::uint8_t>(type[1]) &&
            bytes[i + 2] == static_cast<std::uint8_t>(type[2]) &&
            bytes[i + 3] == static_cast<std::uint8_t>(type[3])) {
            return i;
        }
    }
    return bytes.size();
}

std::size_t findMarker(const Bytes& bytes, std::uint16_t marker, std::size_t start = 0) {
    for (std::size_t i = start; i + 2 <= bytes.size(); ++i) {
        if (bytes[i] == static_cast<std::uint8_t>(marker >> 8U) &&
            bytes[i + 1] == static_cast<std::uint8_t>(marker)) {
            return i;
        }
    }
    return bytes.size();
}

void patchU8(Bytes& bytes, std::size_t offset, std::uint8_t value) {
    if (offset < bytes.size()) {
        bytes[offset] = value;
    }
}

void patchU16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    if (offset + 2 <= bytes.size()) {
        bytes[offset] = static_cast<std::uint8_t>(value >> 8U);
        bytes[offset + 1] = static_cast<std::uint8_t>(value);
    }
}

void patchU32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    if (offset + 4 <= bytes.size()) {
        for (int shift = 24, index = 0; shift >= 0; shift -= 8, ++index) {
            bytes[offset + static_cast<std::size_t>(index)] =
                static_cast<std::uint8_t>(value >> static_cast<unsigned>(shift));
        }
    }
}

void expectValid(const jp2guard::ValidationResult& result, const std::string& name) {
    check(result.ok(), name + " should be accepted but got " +
                            jp2guard::errorCodeName(result.code) + " at " +
                            std::to_string(result.offset) + ": " + result.message);
}

void expectCode(const jp2guard::ValidationResult& result,
                jp2guard::ErrorCode expected,
                const std::string& name) {
    check(result.code == expected,
          name + " expected " + jp2guard::errorCodeName(expected) + " but got " +
              jp2guard::errorCodeName(result.code) + " at " +
              std::to_string(result.offset) + ": " + result.message);
}

Geometry oneTileGeometry() {
    Geometry geometry;
    geometry.width = 64;
    geometry.height = 64;
    geometry.tileWidth = 64;
    geometry.tileHeight = 64;
    return geometry;
}

Geometry twoTileGeometry() {
    Geometry geometry = oneTileGeometry();
    geometry.width = 128;
    return geometry;
}

void testCompliantSamples() {
    expectCode(jp2guard::validate(nullptr, 16), jp2guard::ErrorCode::NullInput,
               "null input pointer");
    expectCode(jp2guard::validate(Bytes{}), jp2guard::ErrorCode::InputTooShort,
               "empty input");

    const Geometry geometry = oneTileGeometry();
    TilePartSpec part;
    const Bytes raw = makeCodestream(geometry, {part});
    const auto rawResult = jp2guard::validate(raw);
    expectValid(rawResult, "single-tile raw codestream");
    check(rawResult.format == jp2guard::InputFormat::RawJ2k, "raw sample should be classified as J2K");
    check(rawResult.componentCount == 1, "raw sample component count");
    check(rawResult.referenceGridSamples == 64U * 64U, "raw sample reference grid");
    check(rawResult.tileCount == 1, "raw sample tile count");
    check(rawResult.tilePartCount == 1, "raw sample tile-part count");

    const Bytes jp2 = makeJp2(raw);
    const auto jp2Result = jp2guard::validate(jp2);
    expectValid(jp2Result, "single-tile JP2");
    check(jp2Result.format == jp2guard::InputFormat::Jp2, "JP2 sample should be classified as JP2");
    check(jp2Result.boxCount >= 5, "JP2 sample should report parsed boxes");

    Geometry multiTile = twoTileGeometry();
    TilePartSpec first;
    first.tileIndex = 0;
    TilePartSpec second;
    second.tileIndex = 1;
    const Bytes multiTileStream = makeCodestream(multiTile, {first, second});
    const auto multiTileResult = jp2guard::validate(makeJp2(multiTileStream));
    expectValid(multiTileResult, "two-tile JP2");
    check(multiTileResult.tileCount == 2, "two-tile sample tile count");
    check(multiTileResult.tilePartCount == 2, "two-tile sample tile-part count");

    TilePartSpec firstOfTwo;
    firstOfTwo.totalParts = 2;
    TilePartSpec secondOfTwo;
    secondOfTwo.tilePartIndex = 1;
    secondOfTwo.totalParts = 2;
    const Bytes multiPart = makeCodestream(geometry, {firstOfTwo, secondOfTwo});
    expectValid(jp2guard::validate(multiPart), "two tile-parts for one tile");

    TilePartSpec zeroPsot;
    zeroPsot.overridePsot = true;
    zeroPsot.psot = 0;
    expectValid(jp2guard::validate(makeCodestream(geometry, {zeroPsot})),
                "zero Psot final tile-part");

    const Bytes decompressed = makeCodestream(geometry, {part}, 2, 0);
    expectValid(jp2guard::validate(decompressed), "two decomposition levels");

    Geometry rgb = oneTileGeometry();
    rgb.components = {
        ComponentSpec{0, 1, 1},
        ComponentSpec{0, 1, 1},
        ComponentSpec{0, 1, 1},
    };
    expectValid(jp2guard::validate(makeCodestream(rgb, {part})), "three-component codestream");

    const Bytes tlmPayload = makeDefaultTlm(0, 18);
    expectValid(jp2guard::validate(makeCodestream(geometry, {part}, 0, 1, true, tlmPayload)),
                "valid TLM marker");

    const Bytes wideTlmPayload = makeWideTlm(0, 18);
    expectValid(jp2guard::validate(makeCodestream(geometry, {part}, 0, 1, true, wideTlmPayload)),
                "valid wide-index TLM marker");

    expectValid(jp2guard::validate(makeJp2(raw, "jpx ", {"jp2 ", "jpx "})),
                "JP2 brand declared as compatible brand");

    Bytes xlFile = makeSignature();
    const Bytes ftyp = makeFtyp();
    xlFile.insert(xlFile.end(), ftyp.begin(), ftyp.end());
    const Bytes xlJp2h = makeExtendedBox("jp2h", makeIhdr(64, 64, 1));
    xlFile.insert(xlFile.end(), xlJp2h.begin(), xlJp2h.end());
    const Bytes xlJp2c = makeExtendedBox("jp2c", raw);
    xlFile.insert(xlFile.end(), xlJp2c.begin(), xlJp2c.end());
    expectValid(jp2guard::validate(xlFile), "valid extended-length boxes");
}

void testJp2HeaderFailures() {
    const Bytes codestream = makeCodestream(oneTileGeometry(), {TilePartSpec{}});

    Bytes missingSignature = makeFtyp();
    const Bytes missingSignatureJp2h = makeBox("jp2h", makeIhdr(64, 64, 1));
    const Bytes missingSignatureJp2c = makeBox("jp2c", codestream);
    missingSignature.insert(missingSignature.end(), missingSignatureJp2h.begin(),
                            missingSignatureJp2h.end());
    missingSignature.insert(missingSignature.end(), missingSignatureJp2c.begin(),
                            missingSignatureJp2c.end());
    expectCode(jp2guard::validate(missingSignature), jp2guard::ErrorCode::InvalidSignature,
               "missing signature box");

    Bytes badSignature = makeJp2(codestream);
    patchU8(badSignature, 8, 0);
    expectCode(jp2guard::validate(badSignature), jp2guard::ErrorCode::InvalidSignature,
               "signature content mismatch");

    Bytes noFtyp = makeSignature();
    const Bytes jp2c = makeBox("jp2c", codestream);
    noFtyp.insert(noFtyp.end(), jp2c.begin(), jp2c.end());
    expectCode(jp2guard::validate(noFtyp), jp2guard::ErrorCode::MissingFileType,
               "missing ftyp box");

    Bytes unsupportedBrand = makeSignature();
    const Bytes badFtyp = makeFtyp("jpx ", {});
    unsupportedBrand.insert(unsupportedBrand.end(), badFtyp.begin(), badFtyp.end());
    const Bytes jp2h = makeBox("jp2h", makeIhdr(64, 64, 1));
    unsupportedBrand.insert(unsupportedBrand.end(), jp2h.begin(), jp2h.end());
    unsupportedBrand.insert(unsupportedBrand.end(), jp2c.begin(), jp2c.end());
    expectCode(jp2guard::validate(unsupportedBrand), jp2guard::ErrorCode::UnsupportedBrand,
               "ftyp without JP2 brand");

    Bytes malformedFtyp = makeSignature();
    appendU32(malformedFtyp, 18);
    appendType(malformedFtyp, "ftyp");
    appendType(malformedFtyp, "jp2 ");
    appendU32(malformedFtyp, 0);
    appendU16(malformedFtyp, 0);
    malformedFtyp.insert(malformedFtyp.end(), jp2h.begin(), jp2h.end());
    malformedFtyp.insert(malformedFtyp.end(), jp2c.begin(), jp2c.end());
    expectCode(jp2guard::validate(malformedFtyp), jp2guard::ErrorCode::InvalidFileType,
               "ftyp length not a multiple of four");

    Bytes zeroLength = makeJp2(codestream);
    const std::size_t jp2hType = findType(zeroLength, "jp2h");
    patchU32(zeroLength, jp2hType - 4, 0);
    expectCode(jp2guard::validate(zeroLength), jp2guard::ErrorCode::ZeroBoxLength,
               "zero LBox");

    Bytes shortLength = makeJp2(codestream);
    const std::size_t shortJp2h = findType(shortLength, "jp2h");
    patchU32(shortLength, shortJp2h - 4, 4);
    expectCode(jp2guard::validate(shortLength), jp2guard::ErrorCode::InvalidBoxHeader,
               "LBox smaller than header");

    Bytes outOfBounds = makeJp2(codestream);
    const std::size_t outJp2h = findType(outOfBounds, "jp2h");
    patchU32(outOfBounds, outJp2h - 4, 0x7FFFFFFFU);
    expectCode(jp2guard::validate(outOfBounds), jp2guard::ErrorCode::BoxOutOfBounds,
               "LBox beyond parent range");

    Bytes xlWrap = makeSignature();
    const Bytes validFtyp = makeFtyp();
    xlWrap.insert(xlWrap.end(), validFtyp.begin(), validFtyp.end());
    appendU32(xlWrap, 1);
    appendType(xlWrap, "jp2h");
    appendU64(xlWrap, std::numeric_limits<std::uint64_t>::max());
    expectCode(jp2guard::validate(xlWrap), jp2guard::ErrorCode::ExtendedLengthOverflow,
               "XLBox wrap");

    Bytes xlTooShort = makeSignature();
    xlTooShort.insert(xlTooShort.end(), validFtyp.begin(), validFtyp.end());
    appendU32(xlTooShort, 1);
    appendType(xlTooShort, "jp2h");
    appendU64(xlTooShort, 12);
    expectCode(jp2guard::validate(xlTooShort), jp2guard::ErrorCode::ExtendedLengthOverflow,
               "XLBox shorter than extended header");

    Bytes nested = makeBox("colr", {1, 0, 0, 0, 0, 0, 16});
    for (int i = 0; i < 6; ++i) {
        nested = makeBox("jp2h", nested);
    }
    Bytes deepFile = makeSignature();
    deepFile.insert(deepFile.end(), validFtyp.begin(), validFtyp.end());
    deepFile.insert(deepFile.end(), nested.begin(), nested.end());
    deepFile.insert(deepFile.end(), jp2c.begin(), jp2c.end());
    jp2guard::ValidationOptions depthOptions;
    depthOptions.limits.maxBoxNestingDepth = 3;
    expectCode(jp2guard::validate(deepFile, depthOptions),
               jp2guard::ErrorCode::NestingDepthExceeded, "nested superbox depth limit");

    jp2guard::ValidationOptions boxCountOptions;
    boxCountOptions.limits.maxBoxes = 3;
    expectCode(jp2guard::validate(makeJp2(codestream), boxCountOptions),
               jp2guard::ErrorCode::BoxCountExceeded, "box count ceiling");

    Bytes childOverflow = makeSignature();
    childOverflow.insert(childOverflow.end(), validFtyp.begin(), validFtyp.end());
    Bytes brokenChild;
    appendU32(brokenChild, 4096);
    appendType(brokenChild, "ihdr");
    const Bytes brokenJp2h = makeBox("jp2h", brokenChild);
    childOverflow.insert(childOverflow.end(), brokenJp2h.begin(), brokenJp2h.end());
    childOverflow.insert(childOverflow.end(), jp2c.begin(), jp2c.end());
    expectCode(jp2guard::validate(childOverflow), jp2guard::ErrorCode::BoxOutOfBounds,
               "nested child crosses superbox boundary");

    Bytes nestedCodestream = makeSignature();
    nestedCodestream.insert(nestedCodestream.end(), validFtyp.begin(), validFtyp.end());
    const Bytes hidingJp2c = makeBox("jp2h", jp2c);
    nestedCodestream.insert(nestedCodestream.end(), hidingJp2c.begin(), hidingJp2c.end());
    expectCode(jp2guard::validate(nestedCodestream), jp2guard::ErrorCode::InvalidBoxHeader,
               "jp2c nested in a superbox");
}

void testCodestreamMarkerFailures() {
    const Geometry geometry = oneTileGeometry();
    const Bytes good = makeCodestream(geometry, {TilePartSpec{}});

    Bytes noSoc = good;
    patchU16(noSoc, 0, 0xFFD9);
    expectCode(jp2guard::validate(makeJp2(noSoc)), jp2guard::ErrorCode::MissingMarker,
               "jp2c without SOC");

    Bytes shortSiz = good;
    const std::size_t siz = findMarker(shortSiz, 0xFF51);
    patchU16(shortSiz, siz + 2, 20);
    expectCode(jp2guard::validate(shortSiz), jp2guard::ErrorCode::InvalidSIZ,
               "truncated SIZ");

    Bytes mismatchedSiz = good;
    const std::size_t mismatchedSizOffset = findMarker(mismatchedSiz, 0xFF51);
    patchU16(mismatchedSiz, mismatchedSizOffset + 2, 44);
    expectCode(jp2guard::validate(mismatchedSiz), jp2guard::ErrorCode::InvalidSIZ,
               "SIZ length does not match Csiz");

    Bytes deepComponent = good;
    const std::size_t deepSiz = findMarker(deepComponent, 0xFF51);
    patchU8(deepComponent, deepSiz + 4 + 36, 39);
    expectCode(jp2guard::validate(deepComponent), jp2guard::ErrorCode::InvalidComponentDepth,
               "component bit depth 40");

    Bytes zeroSubsampling = good;
    const std::size_t zeroSubSiz = findMarker(zeroSubsampling, 0xFF51);
    patchU8(zeroSubsampling, zeroSubSiz + 4 + 37, 0);
    expectCode(jp2guard::validate(zeroSubsampling), jp2guard::ErrorCode::InvalidSIZ,
               "zero component subsampling");

    Bytes zeroComponents = good;
    const std::size_t zeroComponentSiz = findMarker(zeroComponents, 0xFF51);
    patchU16(zeroComponents, zeroComponentSiz + 4 + 34, 0);
    expectCode(jp2guard::validate(zeroComponents), jp2guard::ErrorCode::InvalidSIZ,
               "zero component count");

    Bytes extremeComponent = good;
    const std::size_t extremeSiz = findMarker(extremeComponent, 0xFF51);
    patchU8(extremeComponent, extremeSiz + 4 + 36, 127);
    expectCode(jp2guard::validate(extremeComponent),
               jp2guard::ErrorCode::InvalidComponentDepth, "component bit depth 128");

    Geometry hugeGrid;
    hugeGrid.width = 65536;
    hugeGrid.height = 65536;
    hugeGrid.tileWidth = 64;
    hugeGrid.tileHeight = 64;
    expectCode(jp2guard::validate(makeCodestream(hugeGrid, {TilePartSpec{}})),
               jp2guard::ErrorCode::GridOverflow, "reference grid multiplication overflow");

    Geometry hugeTile = oneTileGeometry();
    hugeTile.width = 1;
    hugeTile.height = 1;
    hugeTile.tileWidth = 65536;
    hugeTile.tileHeight = 65536;
    expectCode(jp2guard::validate(makeCodestream(hugeTile, {TilePartSpec{}})),
               jp2guard::ErrorCode::GridOverflow, "tile area multiplication overflow");

    Bytes badTransform = good;
    const std::size_t cod = findMarker(badTransform, 0xFF52);
    patchU8(badTransform, cod + 4 + 9, 2);
    expectCode(jp2guard::validate(badTransform), jp2guard::ErrorCode::InvalidCOD,
               "invalid wavelet transform");

    Bytes badCodLength = good;
    const std::size_t badCod = findMarker(badCodLength, 0xFF52);
    patchU16(badCodLength, badCod + 2, 13);
    expectCode(jp2guard::validate(badCodLength), jp2guard::ErrorCode::InvalidCOD,
               "COD length mismatch");

    Bytes missingCod = good;
    const std::size_t missingCodOffset = findMarker(missingCod, 0xFF52);
    patchU16(missingCod, missingCodOffset, 0xFF5F);
    expectCode(jp2guard::validate(missingCod), jp2guard::ErrorCode::MarkerOrder,
               "QCD encountered without a preceding COD");

    Bytes shortQcd = good;
    const std::size_t qcd = findMarker(shortQcd, 0xFF5C);
    patchU16(shortQcd, qcd + 2, 3);
    expectCode(jp2guard::validate(shortQcd), jp2guard::ErrorCode::InvalidQCD,
               "truncated QCD");

    Bytes badQcdStyle = good;
    const std::size_t badQcd = findMarker(badQcdStyle, 0xFF5C);
    patchU8(badQcdStyle, badQcd + 4, 3);
    expectCode(jp2guard::validate(badQcdStyle), jp2guard::ErrorCode::InvalidQCD,
               "invalid QCD style");

    Bytes missingQcd = good;
    const std::size_t missingQcdOffset = findMarker(missingQcd, 0xFF5C);
    patchU16(missingQcd, missingQcdOffset, 0xFF5E);
    expectCode(jp2guard::validate(missingQcd), jp2guard::ErrorCode::MissingMarker,
               "main header without QCD");

    Bytes badTlm = makeCodestream(geometry, {TilePartSpec{}}, 0, 1, true, makeDefaultTlm(0, 18));
    const std::size_t tlm = findMarker(badTlm, 0xFF55);
    patchU16(badTlm, tlm + 2, 6);
    expectCode(jp2guard::validate(badTlm), jp2guard::ErrorCode::InvalidTLM,
               "TLM entry length mismatch");

    const Bytes outOfRangeTlm = makeDefaultTlm(1, 18);
    expectCode(jp2guard::validate(
                   makeCodestream(geometry, {TilePartSpec{}}, 0, 1, true, outOfRangeTlm)),
               jp2guard::ErrorCode::TileIndexOutOfRange, "TLM tile index outside SIZ grid");

    const Bytes shortPartTlm = makeDefaultTlm(0, 13);
    expectCode(jp2guard::validate(
                   makeCodestream(geometry, {TilePartSpec{}}, 0, 1, true, shortPartTlm)),
               jp2guard::ErrorCode::InvalidTLM, "TLM tile-part length below SOT plus SOD");
}

void testTilePartFailures() {
    const Geometry geometry = oneTileGeometry();

    Bytes badSotLength = makeCodestream(geometry, {TilePartSpec{}});
    const std::size_t sot = findMarker(badSotLength, 0xFF90);
    patchU16(badSotLength, sot + 2, 11);
    expectCode(jp2guard::validate(badSotLength), jp2guard::ErrorCode::InvalidSOT,
               "Lsot not equal to 10");

    Bytes tileOutOfRange = makeCodestream(geometry, {TilePartSpec{}});
    const std::size_t tileSot = findMarker(tileOutOfRange, 0xFF90);
    patchU16(tileOutOfRange, tileSot + 4, 1);
    expectCode(jp2guard::validate(tileOutOfRange),
               jp2guard::ErrorCode::TileIndexOutOfRange, "SOT tile index outside SIZ grid");

    const Bytes twoTiles = makeCodestream(twoTileGeometry(), {TilePartSpec{}});
    expectCode(jp2guard::validate(twoTiles), jp2guard::ErrorCode::MissingMarker,
               "SIZ declares two tiles but only one tile-part exists");

    TilePartSpec first;
    first.totalParts = 2;
    TilePartSpec duplicate = first;
    expectCode(jp2guard::validate(makeCodestream(geometry, {first, duplicate})),
               jp2guard::ErrorCode::DuplicateTilePart, "duplicate TPsot");

    TilePartSpec startsAtOne;
    startsAtOne.tilePartIndex = 1;
    startsAtOne.totalParts = 2;
    expectCode(jp2guard::validate(makeCodestream(geometry, {startsAtOne})),
               jp2guard::ErrorCode::OutOfOrderTilePart, "first TPsot is not zero");

    TilePartSpec zeroPart;
    zeroPart.totalParts = 0;
    TilePartSpec skippedPart;
    skippedPart.tilePartIndex = 2;
    skippedPart.totalParts = 0;
    expectCode(jp2guard::validate(makeCodestream(geometry, {zeroPart, skippedPart})),
               jp2guard::ErrorCode::OutOfOrderTilePart, "TPsot skips an index");

    TilePartSpec firstPart;
    firstPart.tileIndex = 0;
    firstPart.tilePartIndex = 0;
    firstPart.totalParts = 2;
    TilePartSpec secondPart;
    secondPart.tileIndex = 0;
    secondPart.tilePartIndex = 2;
    secondPart.totalParts = 2;
    expectCode(jp2guard::validate(makeCodestream(twoTileGeometry(), {firstPart, secondPart})),
               jp2guard::ErrorCode::InvalidSOT, "TPsot is not smaller than TNsot");

    TilePartSpec firstTotalTwo;
    firstTotalTwo.totalParts = 2;
    TilePartSpec secondTotalThree;
    secondTotalThree.tilePartIndex = 1;
    secondTotalThree.totalParts = 3;
    expectCode(jp2guard::validate(makeCodestream(geometry, {firstTotalTwo, secondTotalThree})),
               jp2guard::ErrorCode::InvalidSOT, "TNsot changes between tile-parts");

    TilePartSpec beyond;
    beyond.overridePsot = true;
    beyond.psot = std::numeric_limits<std::uint32_t>::max();
    expectCode(jp2guard::validate(makeCodestream(geometry, {beyond})),
               jp2guard::ErrorCode::TilePartBeyondStream, "Psot crosses codestream tail");

    Bytes psotCoversEoc;
    appendU16(psotCoversEoc, 0xFF4F);
    const Bytes siz = makeSiz(geometry);
    psotCoversEoc.insert(psotCoversEoc.end(), siz.begin(), siz.end());
    const Bytes cod = makeCod();
    psotCoversEoc.insert(psotCoversEoc.end(), cod.begin(), cod.end());
    const Bytes qcd = makeQcd();
    psotCoversEoc.insert(psotCoversEoc.end(), qcd.begin(), qcd.end());
    appendU16(psotCoversEoc, 0xFF90);
    appendU16(psotCoversEoc, 10);
    appendU16(psotCoversEoc, 0);
    appendU32(psotCoversEoc, 16);
    appendU8(psotCoversEoc, 0);
    appendU8(psotCoversEoc, 1);
    appendU16(psotCoversEoc, 0xFF93);
    appendU16(psotCoversEoc, 0xFFD9);
    expectCode(jp2guard::validate(psotCoversEoc), jp2guard::ErrorCode::MissingEOC,
               "Psot consumes the EOC marker");

    Bytes missingSod;
    appendU16(missingSod, 0xFF4F);
    missingSod.insert(missingSod.end(), siz.begin(), siz.end());
    missingSod.insert(missingSod.end(), cod.begin(), cod.end());
    missingSod.insert(missingSod.end(), qcd.begin(), qcd.end());
    appendU16(missingSod, 0xFF90);
    appendU16(missingSod, 10);
    appendU16(missingSod, 0);
    appendU32(missingSod, 16);
    appendU8(missingSod, 0);
    appendU8(missingSod, 1);
    appendU16(missingSod, 0xFF10);
    appendU16(missingSod, 2);
    appendU16(missingSod, 0xFFD9);
    expectCode(jp2guard::validate(missingSod), jp2guard::ErrorCode::MissingSOD,
               "tile-part has no SOD");

    Bytes missingEoc = makeCodestream(geometry, {TilePartSpec{}});
    missingEoc.pop_back();
    missingEoc.pop_back();
    expectCode(jp2guard::validate(missingEoc), jp2guard::ErrorCode::MissingEOC,
               "missing EOC");

    Bytes trailing = makeCodestream(geometry, {TilePartSpec{}});
    trailing.push_back(0);
    expectCode(jp2guard::validate(trailing), jp2guard::ErrorCode::TrailingData,
               "bytes after EOC");
}

void testMutationRobustness() {
    const Bytes seed = makeJp2(makeCodestream(oneTileGeometry(), {TilePartSpec{}}));
    std::mt19937 generator(0x5A17U);
    for (int iteration = 0; iteration < 500; ++iteration) {
        Bytes mutated = seed;
        const int edits = 1 + static_cast<int>(generator() % 4U);
        for (int edit = 0; edit < edits; ++edit) {
            const std::size_t offset = generator() % mutated.size();
            mutated[offset] = static_cast<std::uint8_t>(generator());
        }
        if ((generator() & 1U) != 0U) {
            const std::size_t newSize = generator() % (mutated.size() + 1U);
            mutated.resize(newSize);
        }
        (void)jp2guard::validate(mutated);
    }
    check(true, "deterministic mutation smoke test completed");
}

}  // namespace

int main() {
    testCompliantSamples();
    testJp2HeaderFailures();
    testCodestreamMarkerFailures();
    testTilePartFailures();
    testMutationRobustness();

    if (g_failures != 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << g_checks << " checks passed\n";
    return 0;
}
