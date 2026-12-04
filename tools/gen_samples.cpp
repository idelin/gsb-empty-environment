// Generates the fixture corpus used by the unit tests (tests/data) and by
// the CTest CLI checks (build/generated_samples). Every file is produced by
// the hand-rolled builder in tests/exr_sample_builder.hpp; malformed files
// are precise single-class mutations or targeted hand-crafted structures.

#include "exr_sample_builder.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

void patchU32(std::vector<std::uint8_t>& buffer, std::size_t offset,
              std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        buffer[offset + i] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

void patchI32(std::vector<std::uint8_t>& buffer, std::size_t offset,
              std::int32_t value) {
    patchU32(buffer, offset, static_cast<std::uint32_t>(value));
}

void patchU64(std::vector<std::uint8_t>& buffer, std::size_t offset,
              std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        buffer[offset + i] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

void write(const std::string& directory, const std::string& name,
           const std::vector<std::uint8_t>& bytes) {
    exrgen::writeSampleFile(directory, name, bytes);
    std::cout << "wrote " << name << " (" << bytes.size() << " bytes)\n";
}

std::vector<std::uint8_t> duplicateAttributeFile() {
    exrgen::Writer header;
    exrgen::writeCommonAttributes(header, exrgen::CommonHeaderOptions{});
    header.attribute("compression", "compression",
                     exrgen::byteValue(1)); // duplicate
    header.endHeader();
    exrgen::Writer out;
    out.magicVersion(2);
    out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                     header.bytes.end());
    return out.take();
}

std::vector<std::uint8_t> attributeLengthOutOfBoundsFile() {
    exrgen::Writer out;
    out.magicVersion(2);
    out.cstr("compression");
    out.cstr("compression");
    out.i32(1000);
    out.u8(0);
    return out.take();
}

std::vector<std::uint8_t> multipartMissingChunkCountFile() {
    exrgen::Writer out;
    out.magicVersion(2u | exrgen::kFlagMultiPart);
    for (const std::string& name : {"alpha", "beta"}) {
        exrgen::Writer header;
        exrgen::writeCommonAttributes(header, exrgen::CommonHeaderOptions{});
        header.attribute("name", "string", exrgen::stringValue(name));
        header.endHeader();
        out.bytes.insert(out.bytes.end(), header.bytes.begin(),
                         header.bytes.end());
    }
    out.u8(0); // header component terminator, no tables
    return out.take();
}

std::vector<std::uint8_t> hugeTileDecompressionFile() {
    exrgen::TileSampleOptions options;
    options.xMax = 65535;
    options.yMax = 65535;
    options.tileX = 65536;
    options.tileY = 65536;
    options.emptyPayload = true;
    return exrgen::buildTiledSample(options).bytes;
}

} // namespace

int main(int argc, char** argv) {
    const std::string directory = argc > 1 ? argv[1] : "samples";

    using namespace exrgen;

    // ---- Valid corpus -----------------------------------------------------
    write(directory, "valid_scanline.exr",
          buildScanlineSample(ScanlineSampleOptions{}).bytes);
    write(directory, "valid_tiled.exr",
          buildTiledSample(TileSampleOptions{}).bytes);

    std::vector<MultiPartPartSpec> multiSpecs(2);
    multiSpecs[0].name = "scan-part";
    multiSpecs[1].name = "tile-part";
    multiSpecs[1].tiled = true;
    write(directory, "valid_multipart.exr",
          buildMultiPartSample(multiSpecs).bytes);

    ScanlineSampleOptions decreasing;
    decreasing.lineOrder = 1;
    decreasing.reversePhysicalOrder = true;
    write(directory, "valid_decreasing_scanline.exr",
          buildScanlineSample(decreasing).bytes);

    // ---- Malformed corpus -------------------------------------------------
    BuiltFile badMagic = buildScanlineSample(ScanlineSampleOptions{});
    patchU32(badMagic.bytes, 0, 0x00000000u);
    write(directory, "malformed_bad_magic.exr", badMagic.bytes);

    BuiltFile flagConflict = buildScanlineSample(ScanlineSampleOptions{});
    patchU32(flagConflict.bytes, 4, 2u | kFlagMultiPart);
    write(directory, "malformed_version_flags.exr", flagConflict.bytes);

    BuiltFile unknownFlag = buildScanlineSample(ScanlineSampleOptions{});
    patchU32(unknownFlag.bytes, 4, 0x00000102u);
    write(directory, "malformed_unknown_flag.exr", unknownFlag.bytes);

    write(directory, "malformed_duplicate_attribute.exr",
          duplicateAttributeFile());
    write(directory, "malformed_attr_length.exr",
          attributeLengthOutOfBoundsFile());

    ScanlineSampleOptions overflow;
    overflow.xMin = INT32_MIN;
    overflow.xMax = INT32_MAX;
    overflow.yMin = INT32_MIN;
    overflow.yMax = INT32_MAX;
    overflow.emitTableAndChunks = false;
    write(directory, "malformed_window_overflow.exr",
          buildScanlineSample(overflow).bytes);

    BuiltFile reversed = buildScanlineSample(ScanlineSampleOptions{});
    PartLayout& reversedLayout = reversed.parts[0];
    patchU64(reversed.bytes, reversedLayout.tableEntryOffsets[0],
             reversedLayout.chunkOffsets[2]);
    patchU64(reversed.bytes, reversedLayout.tableEntryOffsets[1],
             reversedLayout.chunkOffsets[1]);
    patchU64(reversed.bytes, reversedLayout.tableEntryOffsets[2],
             reversedLayout.chunkOffsets[0]);
    write(directory, "malformed_reversed_offsets.exr", reversed.bytes);

    BuiltFile oob = buildScanlineSample(ScanlineSampleOptions{});
    patchU64(oob.bytes, oob.parts[0].tableEntryOffsets[0], 0x10000000ull);
    write(directory, "malformed_offset_oob.exr", oob.bytes);

    BuiltFile overlap = buildScanlineSample(ScanlineSampleOptions{});
    patchU64(overlap.bytes, overlap.parts[0].tableEntryOffsets[1],
             overlap.parts[0].chunkOffsets[0]);
    write(directory, "malformed_offset_overlap.exr", overlap.bytes);

    BuiltFile coord = buildScanlineSample(ScanlineSampleOptions{});
    patchI32(coord.bytes, coord.parts[0].chunkHeaderOffsets[1], 999);
    write(directory, "malformed_chunk_coord.exr", coord.bytes);

    write(directory, "malformed_huge_chunk.exr", hugeTileDecompressionFile());
    write(directory, "malformed_multipart_no_chunkcount.exr",
          multipartMissingChunkCountFile());

    BuiltFile dataOob = buildScanlineSample(ScanlineSampleOptions{});
    patchI32(dataOob.bytes,
             dataOob.parts[0].chunkHeaderOffsets[0] + 4, 0x7FFFFFFF);
    write(directory, "malformed_chunk_data_oob.exr", dataOob.bytes);

    std::vector<MultiPartPartSpec> mismatchSpecs(2);
    mismatchSpecs[0].name = "scan";
    mismatchSpecs[1].name = "tile";
    mismatchSpecs[1].tiled = true;
    BuiltFile partMismatch = buildMultiPartSample(mismatchSpecs);
    patchI32(partMismatch.bytes,
             partMismatch.parts[1].chunkHeaderOffsets[0], 0);
    write(directory, "malformed_part_mismatch.exr", partMismatch.bytes);

    std::cout << "sample corpus written to " << directory << "\n";
    return 0;
}
