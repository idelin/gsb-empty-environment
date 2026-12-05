#pragma once

// Self-contained in-memory VMDK sample factory for the unit tests. Every
// sample is built with the same canonical on-disk layout the auditor parses,
// so tests can assert exact evidence offsets.

#include "vmdk_audit/vmdk_audit.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace vmdk_test {

using namespace vmdk_audit;

inline void putLe16(std::vector<uint8_t>& image, std::size_t offset, uint16_t value) {
    image[offset] = static_cast<uint8_t>(value);
    image[offset + 1] = static_cast<uint8_t>(value >> 8);
}

inline void putLe32(std::vector<uint8_t>& image, std::size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        image[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>(value >> (8 * i));
    }
}

inline void putLe64(std::vector<uint8_t>& image, std::size_t offset, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        image[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>(value >> (8 * i));
    }
}

struct HeaderSpec {
    uint32_t version = 1;
    uint32_t flags = 0;
    uint64_t capacity = 4096;        // 2 MiB virtual disk
    uint64_t grainSize = 8;          // 4 KiB grains
    uint64_t descriptorOffset = 1;
    uint64_t descriptorSize = 1;
    uint32_t numGTEsPerGT = 512;
    uint64_t rgdOffset = 3;
    uint64_t gdOffset = 2;
    uint64_t overHead = 8;          // header + descriptor + GD + RGD + GT0(4 sec)
    uint16_t compressAlgorithm = 0;
    uint8_t singleLineEnd = 0x0A;
};

inline void writeHeader(std::vector<uint8_t>& image, const HeaderSpec& spec) {
    putLe32(image, layout::kOffMagic, kMagicKdmv);
    putLe32(image, layout::kOffVersion, spec.version);
    putLe32(image, layout::kOffFlags, spec.flags);
    putLe64(image, layout::kOffCapacity, spec.capacity);
    putLe64(image, layout::kOffGrainSize, spec.grainSize);
    putLe64(image, layout::kOffDescriptorOffset, spec.descriptorOffset);
    putLe64(image, layout::kOffDescriptorSize, spec.descriptorSize);
    putLe32(image, layout::kOffNumGTEsPerGT, spec.numGTEsPerGT);
    putLe64(image, layout::kOffRgdOffset, spec.rgdOffset);
    putLe64(image, layout::kOffGdOffset, spec.gdOffset);
    putLe64(image, layout::kOffOverHead, spec.overHead);
    image[layout::kOffUncleanShutdown] = 0;
    image[layout::kOffSingleLineEnd] = spec.singleLineEnd;
    image[layout::kOffNonEmpty] = 0;
    image[layout::kOffDoubleEndChar1] = 0x0A;
    image[layout::kOffDoubleEndChar2] = 0x00;
    putLe16(image, layout::kOffCompressAlgorithm, spec.compressAlgorithm);
}

inline std::string hexCid(uint32_t cid) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08x", static_cast<unsigned>(cid));
    return std::string(buffer);
}

inline std::string baseDescriptorText(uint32_t cid) {
    std::ostringstream out;
    out << "# Disk DescriptorFile\n"
        << "version=1\n"
        << "encoding=\"UTF-8\"\n"
        << "CID=" << hexCid(cid) << "\n"
        << "parentCID=ffffffff\n"
        << "createType=\"monolithicSparse\"\n\n"
        << "# Extent description\n"
        << "RW 4096 SPARSE \"valid.vmdk\"\n\n"
        << "# The Disk Data Base\n"
        << "#DDB\n"
        << "ddb.adapterType = \"lsilogic\"\n";
    return out.str();
}

inline std::string childDescriptorText(uint32_t cid, uint32_t parentCid,
                                       const std::string& parentHint) {
    std::ostringstream out;
    out << "# Disk DescriptorFile\n"
        << "version=1\n"
        << "encoding=\"UTF-8\"\n"
        << "CID=" << hexCid(cid) << "\n"
        << "parentCID=" << hexCid(parentCid) << "\n";
    if (!parentHint.empty()) {
        out << "parentFileNameHint=\"" << parentHint << "\"\n";
    }
    out << "createType=\"monolithicSparse\"\n\n"
        << "# Extent description\n"
        << "RW 4096 SPARSE \"child.vmdk\"\n\n"
        << "#DDB\n"
        << "ddb.adapterType = \"lsilogic\"\n";
    return out.str();
}

struct ImageFixture {
    std::vector<uint8_t> bytes;
    std::string descriptorText;
};

inline void writeDescriptorAt(std::vector<uint8_t>& image, uint64_t sector,
                             const std::string& text) {
    const std::size_t offset = static_cast<std::size_t>(sector) * kSectorSize;
    std::fill(image.begin() + offset,
              image.begin() + offset + kSectorSize, static_cast<uint8_t>(0));
    for (std::size_t i = 0; i < text.size(); ++i) {
        image[offset + i] = static_cast<uint8_t>(text[i]);
    }
}

inline void fillSectorPattern(std::vector<uint8_t>& image, uint32_t sector,
                              uint8_t seed) {
    const std::size_t offset = static_cast<std::size_t>(sector) * kSectorSize;
    for (std::size_t i = 0; i < kSectorSize; ++i) {
        image[offset + i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i));
    }
}

// Canonical valid single-layer image (32 sectors = 16 KiB):
//   sec 0      SparseExtentHeader
//   sec 1      embedded descriptor
//   sec 2      primary GD (GD[0] -> GT0 @ sector 4)
//   sec 3      redundant GD (RGD[0] -> GT0 @ sector 4)
//   sec 4..7   GT0 (512 x u32; GTE[0..2] -> grains at 8/16/24)
//   sec 8..31  grain data (three 8-sector grains)
// overHead = 8 (metadata ends exactly at the first grain).
inline ImageFixture makeValidSingle(uint32_t cid = 0x11111111u) {
    ImageFixture fixture;
    fixture.bytes.assign(32u * kSectorSize, 0);
    writeHeader(fixture.bytes, HeaderSpec{});
    fixture.descriptorText = baseDescriptorText(cid);
    writeDescriptorAt(fixture.bytes, 1, fixture.descriptorText);

    putLe32(fixture.bytes, 2u * kSectorSize + 0, 4); // GD[0]
    putLe32(fixture.bytes, 3u * kSectorSize + 0, 4); // RGD[0]
    putLe32(fixture.bytes, 4u * kSectorSize + 0u * 4, 8);
    putLe32(fixture.bytes, 4u * kSectorSize + 1u * 4, 16);
    putLe32(fixture.bytes, 4u * kSectorSize + 2u * 4, 24);

    fillSectorPattern(fixture.bytes, 8, 0x10);
    fillSectorPattern(fixture.bytes, 16, 0x20);
    fillSectorPattern(fixture.bytes, 24, 0x30);
    return fixture;
}

// Valid two-layer child: identical sound binary layout, descriptor points at
// parent.vmdk with matching CID/parentCID.
inline ImageFixture makeValidChild(uint32_t cid = 0x22222222u,
                                   uint32_t parentCid = 0x11111111u,
                                   const std::string& parentHint = "parent.vmdk") {
    ImageFixture fixture = makeValidSingle(0x11111111u);
    fixture.descriptorText = childDescriptorText(cid, parentCid, parentHint);
    writeDescriptorAt(fixture.bytes, 1, fixture.descriptorText);
    return fixture;
}

inline ChainEntry makeChainEntry(const std::string& hint, uint32_t cid,
                                 uint32_t parentCid, const std::string& parentHint,
                                 const std::string& descriptorText) {
    ChainEntry entry;
    entry.hint = hint;
    entry.cid = cid;
    entry.parentCid = parentCid;
    entry.parentHint = parentHint;
    entry.descriptor.assign(descriptorText.begin(), descriptorText.end());
    return entry;
}

// ---- Malicious samples ----------------------------------------------------

// (1a) descriptorOffset = 2^57 sectors -> offset*512 = 2^66 overflows u64.
inline std::vector<uint8_t> makeOverflowOffset() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe64(image, layout::kOffDescriptorOffset, 1ULL << 57);
    return image;
}

// (1b) capacity = UINT64_MAX -> capacity*512 overflows.
inline std::vector<uint8_t> makeCapacityOverflow() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe64(image, layout::kOffCapacity, UINT64_MAX);
    return image;
}

// (1c) grainSize = 2^63 (power of two) -> grainSize*512 overflows.
inline std::vector<uint8_t> makeGrainByteOverflow() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe64(image, layout::kOffGrainSize, 1ULL << 63);
    return image;
}

// (1d) grainSize not a power of two (12) / below minimum (6) / zero.
inline std::vector<uint8_t> makeGrainSizeInvalid(uint64_t badGrainSize) {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe64(image, layout::kOffGrainSize, badGrainSize);
    return image;
}

inline std::vector<uint8_t> makeBadMagic() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe32(image, 0, 0xDEADBEEFu);
    return image;
}

// (2a) A GT entry redirects a grain onto the GD sector (data covers metadata).
// GT0 slot0 lives at byte 4*512 + 0; its value is changed 8 -> 2 (GD sector).
inline std::vector<uint8_t> makeOverlapDataMetadata() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe32(image, 4u * kSectorSize + 0u * 4, 2);
    return image;
}

// (2b) Primary GD offset points at sector 1, colliding with the descriptor.
inline std::vector<uint8_t> makeMetadataOverlap() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe64(image, layout::kOffGdOffset, 1);
    return image;
}

// (3) GT0 slot1 aliases slot0's physical grain sector 8.
//    slot1 evidence offset = 4*512 + 1*4 = 2052.
inline std::vector<uint8_t> makeAlias() {
    std::vector<uint8_t> image = makeValidSingle().bytes;
    putLe32(image, 4u * kSectorSize + 1u * 4, 8);
    return image;
}

// (4) Primary GD[0] = 4 (GT0) while RGD[0] = 8 (a different GT1); otherwise
// the layout is fully consistent (metadata [0,12), grains from sector 12).
inline ImageFixture makeGdRgdMismatch() {
    ImageFixture fixture;
    fixture.bytes.assign(32u * kSectorSize, 0);
    HeaderSpec spec;
    spec.overHead = 12;
    writeHeader(fixture.bytes, spec);
    fixture.descriptorText = baseDescriptorText(0x11111111u);
    writeDescriptorAt(fixture.bytes, 1, fixture.descriptorText);

    putLe32(fixture.bytes, 2u * kSectorSize, 4); // GD[0] -> GT0 @4  ([4,8))
    putLe32(fixture.bytes, 3u * kSectorSize, 8); // RGD[0] -> GT1 @8 ([8,12))
    putLe32(fixture.bytes, 4u * kSectorSize + 0u * 4, 12);
    putLe32(fixture.bytes, 4u * kSectorSize + 1u * 4, 20);
    // GT1 at sectors 8..11 stays zero-filled.
    fillSectorPattern(fixture.bytes, 12, 0x40);
    fillSectorPattern(fixture.bytes, 20, 0x50);
    return fixture;
}

// (5a) Single descriptor whose CID == parentCID (self reference).
inline ImageFixture makeSelfLoop() {
    ImageFixture fixture = makeValidSingle(0x11111111u);
    fixture.descriptorText =
        childDescriptorText(0x11111111u, 0x11111111u, "self.vmdk");
    writeDescriptorAt(fixture.bytes, 1, fixture.descriptorText);
    return fixture;
}

// (6) parentFileNameHint carries a path traversal sequence.
inline ImageFixture makePathTraversal(
    const std::string& hint = "../../../../etc/passwd") {
    ImageFixture fixture = makeValidSingle(0x33333333u);
    fixture.descriptorText =
        childDescriptorText(0x33333333u, 0x44444444u, hint);
    writeDescriptorAt(fixture.bytes, 1, fixture.descriptorText);
    return fixture;
}

// ---- Offset search helpers for exact assertions --------------------------

inline std::size_t findText(const std::string& haystack, const std::string& needle) {
    const std::size_t pos = haystack.find(needle);
    return pos == std::string::npos ? std::string::npos : pos;
}

inline std::size_t findSubstr(const std::vector<uint8_t>& haystack,
                              const std::string& needle) {
    if (needle.empty()) {
        return 0;
    }
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (haystack[i + j] != static_cast<uint8_t>(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return i;
        }
    }
    return std::string::npos;
}

// Absolute image offset of the unquoted value of `key=...` (case-insensitive).
inline std::size_t findLineValueOffset(const std::vector<uint8_t>& image,
                                       const std::string& key) {
    std::string haystack(reinterpret_cast<const char*>(image.data()), image.size());
    std::string lowerHay = haystack;
    for (char& ch : lowerHay) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    std::string lowerKey = key;
    for (char& ch : lowerKey) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }

    std::size_t pos = lowerHay.find(lowerKey);
    while (pos != std::string::npos) {
        const std::size_t equals = pos + lowerKey.size();
        if (equals < haystack.size() && haystack[equals] == '=') {
            std::size_t value = equals + 1;
            while (value < haystack.size() &&
                   (haystack[value] == ' ' || haystack[value] == '\t')) {
                ++value;
            }
            if (value < haystack.size() && haystack[value] == '"') {
                ++value;
            }
            return value;
        }
        pos = lowerHay.find(lowerKey, pos + 1);
    }
    return std::string::npos;
}

inline void dumpImageFile(const std::string& path,
                          const std::vector<uint8_t>& image) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(image.data()),
                 static_cast<std::streamsize>(image.size()));
}

inline int dumpAllSamples(const std::string& directory) {
    std::filesystem::create_directories(directory);
    const std::string prefix = directory + "/";
    struct Dump {
        const char* name;
        std::vector<uint8_t> bytes;
    };
    std::vector<Dump> samples;
    samples.push_back({"valid.vmdk", makeValidSingle().bytes});
    samples.push_back({"valid_child.vmdk", makeValidChild().bytes});
    samples.push_back({"mal_overflow_offset.vmdk", makeOverflowOffset()});
    samples.push_back({"mal_capacity_overflow.vmdk", makeCapacityOverflow()});
    samples.push_back({"mal_grain_byte_overflow.vmdk", makeGrainByteOverflow()});
    samples.push_back({"mal_grain_invalid.vmdk", makeGrainSizeInvalid(12)});
    samples.push_back({"mal_bad_magic.vmdk", makeBadMagic()});
    samples.push_back({"mal_overlap_data_metadata.vmdk", makeOverlapDataMetadata()});
    samples.push_back({"mal_metadata_overlap.vmdk", makeMetadataOverlap()});
    samples.push_back({"mal_alias.vmdk", makeAlias()});
    samples.push_back({"mal_gd_rgd_mismatch.vmdk", makeGdRgdMismatch().bytes});
    samples.push_back({"mal_self_loop.vmdk", makeSelfLoop().bytes});
    samples.push_back({"mal_path_traversal.vmdk", makePathTraversal().bytes});
    for (const Dump& sample : samples) {
        dumpImageFile(prefix + sample.name, sample.bytes);
        std::printf("wrote %s (%zu bytes)\n", sample.name, sample.bytes.size());
    }
    return 0;
}

} // namespace vmdk_test
