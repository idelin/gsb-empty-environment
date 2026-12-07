// vdi_fixture.hpp - Deterministic VDI v1.1 sample builder for unit tests and
// the sample generator. Test-only helper (not part of the shipped library).
// C++17 standard library only.

#ifndef VDI_AUDIT_TESTS_VDI_FIXTURE_HPP
#define VDI_AUDIT_TESTS_VDI_FIXTURE_HPP

#include "vdi_audit/vdi_audit.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace vdi_fixture {

using vdi_audit::Uuid;
using vdi_audit::kVdiBlockAlignment;
using vdi_audit::kVdiCommentSize;
using vdi_audit::kVdiFileInfoSize;
using vdi_audit::kVdiHeaderSize;
using vdi_audit::kVdiSignatureMagic;
using vdi_audit::kVdiVersion11;
using vdi_audit::kOffBlocksOffset;
using vdi_audit::kOffBlockSize;
using vdi_audit::kOffCylinders;
using vdi_audit::kOffComment;
using vdi_audit::kOffDataOffset;
using vdi_audit::kOffDiskSize;
using vdi_audit::kOffImageFlags;
using vdi_audit::kOffHeads;
using vdi_audit::kOffHeaderSize;
using vdi_audit::kOffImageType;
using vdi_audit::kOffBlocksAllocated;
using vdi_audit::kOffBlocksInHdd;
using vdi_audit::kOffFileInfo;
using vdi_audit::kOffSectors;
using vdi_audit::kOffSignature;
using vdi_audit::kOffUuidCreate;
using vdi_audit::kOffUuidLink;
using vdi_audit::kOffUuidModifier;
using vdi_audit::kOffUuidParent;
using vdi_audit::kOffVersion;

struct Spec {
    std::string name = "sample.vdi";

    // Header fields (defaults describe a small, valid dynamic VDI).
    std::uint32_t version = kVdiVersion11;
    std::uint32_t headerSize = kVdiHeaderSize;
    std::uint32_t imageType = 1; // 1=normal/dynamic, 2=static, 3=differencing
    std::uint32_t imageFlags = 0;
    std::string comment = "vdi-audit deterministic fixture";

    std::uint32_t offBlocks = kVdiHeaderSize;
    std::uint32_t offData = 0; // 0 => align after the BAT to 4096

    std::uint32_t cylinders = 1;
    std::uint32_t heads = 1;
    std::uint32_t sectorsPerTrack = 16; // 1*1*16*512 = 8192
    std::uint64_t diskSize = 0;         // 0 => blocksInHdd * blockSize

    std::uint32_t blockSize = 4096;
    std::uint32_t blocksInHdd = 2;
    std::uint32_t blocksAllocated = 0; // 0 => derive from non-free BAT entries

    Uuid createUuid = vdi_audit::makeUuidFromSeed(1001);
    Uuid modifierUuid = vdi_audit::makeUuidFromSeed(1002);
    Uuid linkUuid;                 // all-zero by default (no link edge)
    Uuid parentUuid;               // all-zero by default (base image)

    // Explicit BAT. When empty and identityBat is true, an identity map is
    // generated; otherwise every entry is kVdiBatFree.
    std::vector<std::uint32_t> bat;
    bool identityBat = false;

    // Fill every referenced physical block with a deterministic pattern.
    bool fillData = true;

    // Optional final mutation of the serialized image (malicious samples).
    std::function<void(std::vector<std::uint8_t>&)> patch;
};

inline void putU16(std::vector<std::uint8_t>& out, std::size_t offset,
                   std::uint16_t value) {
    out[offset] = static_cast<std::uint8_t>(value & 0xFFu);
    out[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

inline void putU32(std::vector<std::uint8_t>& out, std::size_t offset,
                   std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out[offset + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline void putU64(std::vector<std::uint8_t>& out, std::size_t offset,
                   std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out[offset + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline std::uint64_t alignUp64(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

// Configure a small consistent geometry: one cylinder/head, CHS sectors chosen
// so that cylinders*heads*sectors*512 == diskSize.
inline void configureGeometry(Spec& spec, std::uint32_t blocks,
                              std::uint32_t blockSize) {
    spec.blockSize = blockSize;
    spec.blocksInHdd = blocks;
    spec.diskSize = static_cast<std::uint64_t>(blocks) * blockSize;
    spec.cylinders = 1;
    spec.heads = 1;
    spec.sectorsPerTrack = static_cast<std::uint32_t>(spec.diskSize / 512);
}

// Serialize a Spec into a complete VDI image byte vector.
inline std::vector<std::uint8_t> buildBytes(const Spec& spec) {
    Spec s = spec; // local copy so derived fields can be filled in

    if (s.bat.empty()) {
        s.bat.assign(s.blocksInHdd, vdi_audit::kVdiBatFree);
        if (s.identityBat) {
            for (std::uint32_t i = 0; i < s.blocksInHdd; ++i) {
                s.bat[i] = i;
            }
        }
    }
    if (s.bat.size() != s.blocksInHdd) {
        s.bat.resize(s.blocksInHdd, vdi_audit::kVdiBatFree);
    }

    std::uint32_t allocatedFromBat = 0;
    std::uint32_t maxPhysical = 0;
    bool hasPhysical = false;
    for (std::uint32_t entry : s.bat) {
        if (entry != vdi_audit::kVdiBatFree) {
            ++allocatedFromBat;
            if (!hasPhysical || entry > maxPhysical) {
                maxPhysical = entry;
                hasPhysical = true;
            }
        }
    }
    if (s.blocksAllocated == 0) {
        s.blocksAllocated = allocatedFromBat;
    }
    if (s.diskSize == 0) {
        s.diskSize = static_cast<std::uint64_t>(s.blocksInHdd) * s.blockSize;
    }
    if (s.sectorsPerTrack == 0 && s.heads != 0 && s.cylinders != 0) {
        std::uint64_t chs = static_cast<std::uint64_t>(s.cylinders) * s.heads *
                            512ull;
        if (chs == s.diskSize) {
            s.sectorsPerTrack = static_cast<std::uint32_t>(s.diskSize / 512 /
                                                           s.cylinders / s.heads);
        }
    }

    std::uint64_t batBytes = static_cast<std::uint64_t>(s.bat.size()) * 4ull;
    if (s.offData == 0) {
        s.offData = static_cast<std::uint32_t>(
            alignUp64(static_cast<std::uint64_t>(s.offBlocks) + batBytes,
                      kVdiBlockAlignment));
    }

    // Size the materialized file from the *declared* allocated block count
    // only. Malicious BAT entries may carry huge physical indices (e.g.
    // 0xFFFFFFFE); expanding the file to cover them would make the fixture
    // builder allocate exabytes. The auditor is expected to reject those
    // entries via BAT out-of-bounds / beyond-EOF checks. Pattern writes that
    // fall outside the buffer are skipped below.
    std::uint64_t dataAreaBytes =
        static_cast<std::uint64_t>(s.blocksAllocated) * s.blockSize;
    (void)hasPhysical;
    (void)maxPhysical;

    std::uint64_t totalSize =
        std::max<std::uint64_t>(kVdiHeaderSize,
                                static_cast<std::uint64_t>(s.offBlocks) + batBytes);
    totalSize = std::max(totalSize,
                         static_cast<std::uint64_t>(s.offData) + dataAreaBytes);

    std::vector<std::uint8_t> image(static_cast<std::size_t>(totalSize), 0);

    // Header.
    const char* magic = vdi_audit::kVdiFileInfoMagic;
    std::size_t magicLength = std::strlen(magic);
    std::memcpy(image.data() + kOffFileInfo, magic,
               std::min<std::size_t>(magicLength, kVdiFileInfoSize));
    putU32(image, kOffSignature, kVdiSignatureMagic);
    putU32(image, kOffVersion, s.version);
    putU32(image, kOffHeaderSize, s.headerSize);
    putU32(image, kOffImageType, s.imageType);
    putU32(image, kOffImageFlags, s.imageFlags);
    std::size_t commentLength =
        std::min<std::size_t>(s.comment.size(), kVdiCommentSize - 1u);
    std::memcpy(image.data() + kOffComment, s.comment.data(), commentLength);
    putU32(image, kOffBlocksOffset, s.offBlocks);
    putU32(image, kOffDataOffset, s.offData);
    putU32(image, kOffCylinders, s.cylinders);
    putU32(image, kOffHeads, s.heads);
    putU32(image, kOffSectors, s.sectorsPerTrack);
    putU64(image, kOffDiskSize, s.diskSize);
    putU32(image, kOffBlockSize, s.blockSize);
    putU32(image, kOffBlocksInHdd, s.blocksInHdd);
    putU32(image, kOffBlocksAllocated, s.blocksAllocated);
    std::memcpy(image.data() + kOffUuidCreate, s.createUuid.bytes.data(), 16);
    std::memcpy(image.data() + kOffUuidModifier, s.modifierUuid.bytes.data(), 16);
    std::memcpy(image.data() + kOffUuidLink, s.linkUuid.bytes.data(), 16);
    std::memcpy(image.data() + kOffUuidParent, s.parentUuid.bytes.data(), 16);

    // BAT.
    for (std::uint32_t i = 0; i < s.bat.size(); ++i) {
        putU32(image,
               static_cast<std::size_t>(s.offBlocks) +
                   static_cast<std::size_t>(i) * 4u,
               s.bat[i]);
    }

    // Deterministic data blocks (pattern includes physical + logical-ish seed).
    if (s.fillData && s.blockSize != 0) {
        for (std::uint32_t logical = 0; logical < s.bat.size(); ++logical) {
            std::uint32_t physical = s.bat[logical];
            if (physical == vdi_audit::kVdiBatFree) {
                continue;
            }
            std::size_t blockOffset =
                static_cast<std::size_t>(s.offData) +
                static_cast<std::size_t>(physical) * s.blockSize;
            if (blockOffset + s.blockSize > image.size()) {
                continue; // crafted layouts may be intentionally out of bounds
            }
            for (std::uint32_t byte = 0; byte < s.blockSize; ++byte) {
                image[blockOffset + byte] =
                    static_cast<std::uint8_t>((physical * 31u + logical * 7u +
                                               byte) & 0xFFu);
            }
        }
    }

    if (s.patch) {
        s.patch(image);
    }
    return image;
}

inline bool writeBytes(const std::string& path,
                       const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

// Per-process unique temporary directory under $TMPDIR (or ./vdi_tmp fallback).
inline std::string tempDirectory() {
    const char* envTmp = std::getenv("TMPDIR");
    std::filesystem::path base;
    if (envTmp != nullptr && *envTmp != '\0') {
        base = std::filesystem::path(envTmp);
    } else {
        base = std::filesystem::path("vdi_audit_tmp");
    }
    base /= "vdi_audit_unittests";
    std::error_code error;
    std::filesystem::create_directories(base, error);
    return base.string();
}

inline std::string uniquePath(const std::string& directory,
                              const std::string& fileBase) {
    static std::uint64_t counter = 0;
    std::uint64_t tick =
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
    ++counter;
    std::filesystem::path path(directory);
    path /= fileBase + "." + std::to_string(tick) + "." +
            std::to_string(counter) + ".vdi";
    return path.string();
}

inline std::string writeSpecFile(const Spec& spec, const std::string& directory) {
    std::string path = uniquePath(directory, spec.name);
    std::vector<std::uint8_t> bytes = buildBytes(spec);
    if (!writeBytes(path, bytes)) {
        return std::string();
    }
    return path;
}

} // namespace vdi_fixture

#endif // VDI_AUDIT_TESTS_VDI_FIXTURE_HPP
