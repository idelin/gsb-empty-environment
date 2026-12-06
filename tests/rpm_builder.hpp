// Shared, header-only RPM v4 sample factory.
//
// The same fixture catalogue drives:
//   * the self-contained C++ unit tests (in-memory buffers), and
//   * tools/gen_fixtures.cpp (writes tests/fixtures/*.rpm for the CLI tests).
// Every attack sample is built from the exact wire grammar implemented by
// rpmscan, with a single deliberately broken invariant where practical.

#pragma once

#include "rpmscan/rpmscan.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace rpmtest {

constexpr std::int32_t kAutoOffset = -1;

constexpr std::uint32_t kMagicHeader = 0x8EADE801u;

constexpr std::uint32_t kTypeInt16 = 3;
constexpr std::uint32_t kTypeInt32 = 4;
constexpr std::uint32_t kTypeInt64 = 5;
constexpr std::uint32_t kTypeString = 6;
constexpr std::uint32_t kTypeBin = 7;
constexpr std::uint32_t kTypeStringArray = 8;

inline void appendBe16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

inline void appendBe32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    out.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

inline void appendBe64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
    }
}

inline void putBe16At(std::vector<std::uint8_t>& buffer, std::size_t offset,
                      std::uint16_t value) {
    buffer[offset] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    buffer[offset + 1] = static_cast<std::uint8_t>(value & 0xffu);
}

inline std::vector<std::uint8_t> be16(std::uint16_t value) {
    std::vector<std::uint8_t> out;
    appendBe16(out, value);
    return out;
}

inline std::vector<std::uint8_t> be32(std::uint32_t value) {
    std::vector<std::uint8_t> out;
    appendBe32(out, value);
    return out;
}

inline std::vector<std::uint8_t> be64(std::uint64_t value) {
    std::vector<std::uint8_t> out;
    appendBe64(out, value);
    return out;
}

inline std::vector<std::uint8_t> cstring(const std::string& value) {
    std::vector<std::uint8_t> out(value.begin(), value.end());
    out.push_back(0);
    return out;
}

inline std::vector<std::uint8_t> stringArray(
    const std::vector<std::string>& values) {
    std::vector<std::uint8_t> out;
    for (const std::string& value : values) {
        const auto part = cstring(value);
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

// A 16-byte region trailer record (index-entry shaped), as stored in the
// data region by tag 62/63.
inline std::vector<std::uint8_t> trailerRecord(std::uint32_t tag,
                                               std::uint32_t type,
                                               std::int32_t signedOffset,
                                               std::uint32_t count) {
    std::vector<std::uint8_t> out;
    appendBe32(out, tag);
    appendBe32(out, type);
    appendBe32(out, static_cast<std::uint32_t>(signedOffset));
    appendBe32(out, count);
    return out;
}

struct Entry {
    std::uint32_t tag = 0;
    std::uint32_t type = 0;
    std::uint32_t count = 1;
    // kAutoOffset (-1): assign a layout offset with type alignment.
    // Any value >= 0 is an explicit data-region offset.
    std::int32_t offset = kAutoOffset;
    std::vector<std::uint8_t> data;
};

struct BuiltHeader {
    std::vector<std::uint8_t> bytes;
    std::uint32_t nindex = 0;
    std::uint32_t hsize = 0;
    std::size_t indexBytes = 0;
};

inline std::uint32_t autoAlignment(std::uint32_t type) {
    switch (type) {
    case kTypeInt16: return 2;
    case kTypeInt32: return 4;
    case kTypeInt64: return 8;
    default: return 1;
    }
}

// Serializes a Header: 16-byte intro, nindex x 16-byte index entries and the
// data pool.  Auto offsets are packed with per-type alignment; explicit
// offsets place data at the requested data-relative position (overlaps are
// allowed so attack samples can be expressed).
inline BuiltHeader buildHeader(std::vector<Entry> entries) {
    std::size_t cursor = 0;
    for (Entry& entry : entries) {
        if (entry.offset == kAutoOffset) {
            const std::uint32_t alignment = autoAlignment(entry.type);
            const std::size_t aligned =
                (cursor + alignment - 1u) & ~(static_cast<std::size_t>(alignment) - 1u);
            entry.offset = static_cast<std::int32_t>(aligned);
            cursor = aligned + entry.data.size();
        }
    }

    std::size_t hsize = 0;
    for (const Entry& entry : entries) {
        const std::size_t end =
            static_cast<std::size_t>(entry.offset) + entry.data.size();
        hsize = std::max(hsize, end);
    }

    std::vector<std::uint8_t> data(hsize, 0);
    for (const Entry& entry : entries) {
        if (!entry.data.empty()) {
            std::memcpy(data.data() + static_cast<std::size_t>(entry.offset),
                        entry.data.data(), entry.data.size());
        }
    }

    BuiltHeader built;
    built.nindex = static_cast<std::uint32_t>(entries.size());
    built.hsize = static_cast<std::uint32_t>(hsize);
    built.indexBytes = entries.size() * 16u;
    built.bytes.reserve(16 + built.indexBytes + hsize);
    appendBe32(built.bytes, kMagicHeader);
    appendBe32(built.bytes, 0);  // reserved
    appendBe32(built.bytes, built.nindex);
    appendBe32(built.bytes, built.hsize);
    for (const Entry& entry : entries) {
        appendBe32(built.bytes, entry.tag);
        appendBe32(built.bytes, entry.type);
        appendBe32(built.bytes, static_cast<std::uint32_t>(entry.offset));
        appendBe32(built.bytes, entry.count);
    }
    built.bytes.insert(built.bytes.end(), data.begin(), data.end());
    return built;
}

inline std::vector<std::uint8_t> makeLead(
    const std::string& name = "demo-1.0-1.aarch64", std::uint16_t type = 0,
    std::uint16_t signatureType = 5, std::uint8_t major = 3,
    std::uint8_t minor = 0, bool magicOk = true, bool nameAllA = false) {
    std::vector<std::uint8_t> lead(96, 0);
    const std::uint8_t magic[4] = {0xED, 0xAB, 0xEE, 0xDB};
    if (magicOk) {
        std::memcpy(lead.data(), magic, sizeof(magic));
    }
    lead[4] = major;
    lead[5] = minor;
    putBe16At(lead, 6, type);
    putBe16At(lead, 8, 0);  // archnum
    if (nameAllA) {
        std::memset(lead.data() + 10, 'A', 66);
    } else {
        std::string trimmed = name;
        if (trimmed.size() > 65) {
            trimmed.resize(65);
        }
        std::memcpy(lead.data() + 10, trimmed.data(), trimmed.size());
        // Remaining bytes are zero from initialization => NUL terminated.
    }
    putBe16At(lead, 76, 0);       // osnum
    putBe16At(lead, 78, signatureType);
    return lead;
}

inline std::vector<std::uint8_t> makePayload(std::uint32_t length = 64) {
    std::vector<std::uint8_t> payload(length);
    for (std::uint32_t i = 0; i < length; ++i) {
        payload[i] = static_cast<std::uint8_t>(0x40u + (i & 0x3fu));
    }
    return payload;
}

inline std::size_t alignTo8(std::size_t value) {
    return (value + 7u) & ~static_cast<std::size_t>(7u);
}

// Lays out Lead + Signature Header + zero padding to an 8-byte boundary +
// Main Header + payload.
inline std::vector<std::uint8_t> assembleRpm(
    const std::vector<std::uint8_t>& lead,
    const std::vector<std::uint8_t>& signatureHeader,
    const std::vector<std::uint8_t>& mainHeader,
    const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> image = lead;
    image.insert(image.end(), signatureHeader.begin(), signatureHeader.end());
    const std::size_t mainOffset = alignTo8(image.size());
    while (image.size() < mainOffset) {
        image.push_back(0);
    }
    image.insert(image.end(), mainHeader.begin(), mainHeader.end());
    image.insert(image.end(), payload.begin(), payload.end());
    return image;
}

inline Entry regionEntry(std::uint32_t regionTag, std::uint32_t ril) {
    return Entry{regionTag, kTypeBin, 16, kAutoOffset,
                 trailerRecord(regionTag, kTypeBin,
                               -static_cast<std::int32_t>(ril) * 16, 16)};
}

// Prepends the correct region entry; ril equals the total number of index
// entries (region entry included).
inline std::vector<Entry> withRegion(std::uint32_t regionTag,
                                    std::vector<Entry> meta) {
    std::vector<Entry> all;
    all.reserve(meta.size() + 1);
    all.push_back(regionEntry(regionTag, static_cast<std::uint32_t>(meta.size()) + 1u));
    all.insert(all.end(), std::make_move_iterator(meta.begin()),
               std::make_move_iterator(meta.end()));
    return all;
}

// The eight non-region tags of the compliant minimal Main Header.
inline std::vector<Entry> benignMainMeta() {
    return {
        Entry{1000, kTypeString, 1, kAutoOffset, cstring("demo")},
        Entry{1001, kTypeString, 1, kAutoOffset, cstring("1.0")},
        Entry{1002, kTypeString, 1, kAutoOffset, cstring("1")},
        Entry{1116, kTypeInt32, 1, kAutoOffset, be32(0)},
        Entry{1117, kTypeStringArray, 1, kAutoOffset,
              stringArray({"hello.txt"})},
        Entry{1118, kTypeStringArray, 1, kAutoOffset,
              stringArray({"/opt/demo/"})},
        Entry{1028, kTypeInt32, 1, kAutoOffset, be32(5)},
        Entry{1030, kTypeInt16, 1, kAutoOffset, be16(0100644)},
    };
}

inline std::vector<Entry> benignMainEntries() {
    return withRegion(63, benignMainMeta());
}

// Builds the coupled file-table Main Header (region included).
inline std::vector<Entry> fileTableMain(
    const std::vector<std::int32_t>& dirIndexes,
    const std::vector<std::string>& basenames,
    const std::vector<std::string>& dirnames,
    const std::vector<std::uint64_t>& sizes,
    const std::vector<std::uint16_t>& modes, bool useLongSizes = false) {
    std::vector<Entry> meta;
    meta.push_back(Entry{1000, kTypeString, 1, kAutoOffset, cstring("demo")});
    meta.push_back(Entry{1001, kTypeString, 1, kAutoOffset, cstring("1.0")});
    meta.push_back(Entry{1002, kTypeString, 1, kAutoOffset, cstring("1")});

    std::vector<std::uint8_t> dirIndexData;
    for (std::int32_t value : dirIndexes) {
        appendBe32(dirIndexData, static_cast<std::uint32_t>(value));
    }
    meta.push_back(Entry{1116, kTypeInt32,
                         static_cast<std::uint32_t>(dirIndexes.size()),
                         kAutoOffset, std::move(dirIndexData)});
    meta.push_back(Entry{1117, kTypeStringArray,
                         static_cast<std::uint32_t>(basenames.size()),
                         kAutoOffset, stringArray(basenames)});
    meta.push_back(Entry{1118, kTypeStringArray,
                         static_cast<std::uint32_t>(dirnames.size()),
                         kAutoOffset, stringArray(dirnames)});

    if (useLongSizes) {
        std::vector<std::uint8_t> sizeData;
        for (std::uint64_t value : sizes) {
            appendBe64(sizeData, value);
        }
        meta.push_back(Entry{5008, kTypeInt64,
                             static_cast<std::uint32_t>(sizes.size()),
                             kAutoOffset, std::move(sizeData)});
    } else {
        std::vector<std::uint8_t> sizeData;
        for (std::uint64_t value : sizes) {
            appendBe32(sizeData, static_cast<std::uint32_t>(value));
        }
        meta.push_back(Entry{1028, kTypeInt32,
                             static_cast<std::uint32_t>(sizes.size()),
                             kAutoOffset, std::move(sizeData)});
    }

    std::vector<std::uint8_t> modeData;
    for (std::uint16_t value : modes) {
        appendBe16(modeData, value);
    }
    meta.push_back(Entry{1030, kTypeInt16,
                         static_cast<std::uint32_t>(modes.size()),
                         kAutoOffset, std::move(modeData)});

    return withRegion(63, std::move(meta));
}

struct SigOptions {
    enum class ShaMode { Correct, TamperHex, Malformed, Omit };
    ShaMode sha = ShaMode::Correct;
    bool includeSize = true;
    bool includePayloadSize = true;
    std::uint32_t sizeValue = 64;
    std::uint64_t payloadSizeValue = 64;
};

// Builds Signature Header entries (region 62 included) with the SHA-256 tag
// computed over the already-serialized Main Header bytes.
inline std::vector<Entry> buildSigEntries(
    const std::vector<std::uint8_t>& mainHeaderBytes,
    const SigOptions& options = SigOptions{}) {
    std::string digest = rpmscan::sha256Hex(mainHeaderBytes.data(),
                                            mainHeaderBytes.size());
    if (options.sha == SigOptions::ShaMode::TamperHex) {
        digest[0] = (digest[0] == '0') ? '1' : '0';
    } else if (options.sha == SigOptions::ShaMode::Malformed) {
        digest.assign(64, 'z');
    }

    std::vector<Entry> meta;
    if (options.sha != SigOptions::ShaMode::Omit) {
        meta.push_back(Entry{273, kTypeString, 1, kAutoOffset, cstring(digest)});
    }
    if (options.includeSize) {
        meta.push_back(Entry{1000, kTypeInt32, 1, kAutoOffset,
                             be32(options.sizeValue)});
    }
    if (options.includePayloadSize) {
        meta.push_back(Entry{1019, kTypeInt64, 1, kAutoOffset,
                             be64(options.payloadSizeValue)});
    }
    return withRegion(62, std::move(meta));
}

inline std::vector<std::uint8_t> packageFromMainEntries(
    std::vector<Entry> mainEntries, const SigOptions& sigOptions = SigOptions{},
    const std::vector<std::uint8_t>& lead = makeLead(),
    std::uint32_t payloadLength = 64) {
    const std::vector<std::uint8_t> payload = makePayload(payloadLength);
    BuiltHeader mainBuilt = buildHeader(std::move(mainEntries));
    std::vector<Entry> sigEntries = buildSigEntries(mainBuilt.bytes, sigOptions);
    BuiltHeader sigBuilt = buildHeader(std::move(sigEntries));
    return assembleRpm(lead, sigBuilt.bytes, mainBuilt.bytes, payload);
}

// ---------------------------------------------------------------------------
// Fixture catalogue.
// ---------------------------------------------------------------------------

enum class FixtureKind {
    Benign,
    LeadTooShort,
    BadLeadMagic,
    BadLeadMajor,
    BadLeadMinor,
    BadLeadType,
    BadLeadSigType,
    LeadNameNoNul,
    BadSigMagic,
    SigReservedNonZero,
    BadMainMagic,
    MainTruncated,
    RegionSmuggle,
    RegionPositiveOffset,
    RegionBadTrailerTag,
    RegionBadTrailerType,
    RegionBadTrailerLength,
    RegionTrailerOob,
    RegionDuplicateTag,
    IndexOverlap,
    MisalignedInt16,
    MisalignedInt32,
    MisalignedInt64,
    StringUnterminated,
    DirIndexOob,
    FileTableCountMismatch,
    PathTraversal,
    EmptyBasename,
    PathNotAbsolute,
    DuplicatePath,
    SigSizeMismatch,
    PayloadSizeMismatch,
    FileSizeOverflow,
    ShaTamperTag,
    ShaTamperHeader,
    ShaMalformed,
    ShaMissing,
};

struct FixtureInfo {
    FixtureKind kind;
    const char* fileName;
    // Expected primary code name; nullptr for the accepted benign sample.
    const char* expectedCode;
    bool shouldAccept;
    const char* description;
};

inline const std::vector<FixtureInfo>& fixtureCatalog() {
    static const std::vector<FixtureInfo> catalog = {
        {FixtureKind::Benign, "benign.rpm", nullptr, true,
         "compliant minimal RPM v4 package with valid region and SHA-256"},
        {FixtureKind::LeadTooShort, "lead_truncated.rpm", "FileTooShort", false,
         "image shorter than the 96-byte Lead"},
        {FixtureKind::BadLeadMagic, "lead_bad_magic.rpm", "LeadMagic", false,
         "Lead magic bytes corrupted"},
        {FixtureKind::BadLeadMajor, "lead_bad_major.rpm", "LeadVersion", false,
         "Lead major version is 2 instead of 3"},
        {FixtureKind::BadLeadMinor, "lead_bad_minor.rpm", "LeadVersion", false,
         "Lead minor version is 1 instead of 0"},
        {FixtureKind::BadLeadType, "lead_bad_type.rpm", "LeadType", false,
         "Lead type 9 is outside {0,1}"},
        {FixtureKind::BadLeadSigType, "lead_bad_sigtype.rpm",
         "LeadSignatureType", false, "Lead signature_type is 6 instead of 5"},
        {FixtureKind::LeadNameNoNul, "lead_name_no_nul.rpm", "LeadNameNul",
         false, "Lead name[66] has no NUL terminator"},
        {FixtureKind::BadSigMagic, "sig_bad_magic.rpm", "HeaderMagic", false,
         "Signature Header intro magic corrupted"},
        {FixtureKind::SigReservedNonZero, "sig_reserved_nonzero.rpm",
         "HeaderReserved", false, "Signature Header reserved word is nonzero"},
        {FixtureKind::BadMainMagic, "main_bad_magic.rpm", "HeaderMagic", false,
         "Main Header intro magic corrupted"},
        {FixtureKind::MainTruncated, "main_truncated.rpm", "HeaderTruncated",
         false, "Main Header intro cut off by end of file"},
        {FixtureKind::RegionSmuggle, "region_smuggle.rpm", "RegionRilMismatch",
         false, "region trailer ril=9 while nindex=10 after smuggled tag"},
        {FixtureKind::RegionPositiveOffset, "region_positive_offset.rpm",
         "RegionTrailerBadOffset", false,
         "region trailer signed offset is positive"},
        {FixtureKind::RegionBadTrailerTag, "region_bad_trailer_tag.rpm",
         "RegionTrailerBadTag", false,
         "region trailer tag field does not match 63"},
        {FixtureKind::RegionBadTrailerType, "region_bad_trailer_type.rpm",
         "RegionTrailerBadType", false,
         "region trailer record type is INT32 instead of BIN"},
        {FixtureKind::RegionBadTrailerLength, "region_bad_trailer_length.rpm",
         "RegionTrailerBadLength", false,
         "region trailer record count is 8 instead of 16"},
        {FixtureKind::RegionTrailerOob, "region_trailer_oob.rpm",
         "RegionTrailerOutOfBounds", false,
         "region trailer pointer+16 escapes the data region"},
        {FixtureKind::RegionDuplicateTag, "region_duplicate_tag.rpm",
         "DuplicateTag", false, "two tag-63 region index entries"},
        {FixtureKind::IndexOverlap, "index_overlap.rpm", "DataRangeOverlap",
         false, "two INT32 index entries claim overlapping data intervals"},
        {FixtureKind::MisalignedInt16, "misaligned_int16.rpm",
         "MisalignedInteger", false, "INT16 offset 511 is odd"},
        {FixtureKind::MisalignedInt32, "misaligned_int32.rpm",
         "MisalignedInteger", false, "INT32 offset 513 is not 4-aligned"},
        {FixtureKind::MisalignedInt64, "misaligned_int64.rpm",
         "MisalignedInteger", false, "INT64 offset 522 is not 8-aligned"},
        {FixtureKind::StringUnterminated, "string_unterminated.rpm",
         "StringUnterminated", false,
         "second STRING_ARRAY entry runs to hsize without NUL"},
        {FixtureKind::DirIndexOob, "dirindex_oob.rpm",
         "DirIndexOutOfRange", false, "DIRINDEXES[1]=7 with DIRNAMES length 2"},
        {FixtureKind::FileTableCountMismatch, "filetable_count_mismatch.rpm",
         "FileTableCountMismatch", false,
         "DIRNAMES count 3 differs from DIRINDEXES/BASENAMES count 2"},
        {FixtureKind::PathTraversal, "path_traversal.rpm", "PathTraversal",
         false, "basename contains ../../../etc/passwd"},
        {FixtureKind::EmptyBasename, "path_empty_basename.rpm",
         "EmptyBasename", false, "BASENAMES entry is empty"},
        {FixtureKind::PathNotAbsolute, "path_not_absolute.rpm",
         "PathNotAbsolute", false, "DIRNAMES lacks a leading slash"},
        {FixtureKind::DuplicatePath, "path_duplicate.rpm", "DuplicatePath",
         false, "two file rows resolve to the same absolute path"},
        {FixtureKind::SigSizeMismatch, "sig_size_mismatch.rpm",
         "SignatureSizeMismatch", false,
         "RPMSIGTAG_SIZE=65 but payload is 64 bytes"},
        {FixtureKind::PayloadSizeMismatch, "payload_size_mismatch.rpm",
         "PayloadSizeMismatch", false,
         "RPMSIGTAG_PAYLOADSIZE=999 but payload is 64 bytes"},
        {FixtureKind::FileSizeOverflow, "file_size_overflow.rpm",
         "FileSizeOverflow", false,
         "LONGFILESIZES [UINT64_MAX,1] accumulates with overflow"},
        {FixtureKind::ShaTamperTag, "sha_tamper_tag.rpm", "Sha256Mismatch",
         false, "RPMSIGTAG_SHA256 hex nibble altered"},
        {FixtureKind::ShaTamperHeader, "sha_tamper_header.rpm",
         "Sha256Mismatch", false,
         "Main Header byte flipped after the digest was computed"},
        {FixtureKind::ShaMalformed, "sha_malformed.rpm", "Sha256Malformed",
         false, "SHA-256 tag is 64 non-hex characters"},
        {FixtureKind::ShaMissing, "sha_missing.rpm", "Sha256Missing", false,
         "Signature Header omits RPMSIGTAG_SHA256"},
    };
    return catalog;
}

inline std::vector<std::uint8_t> makeFixture(FixtureKind kind) {
    const std::vector<std::uint8_t> payload = makePayload(64);

    switch (kind) {
    case FixtureKind::Benign:
        return packageFromMainEntries(benignMainEntries());

    case FixtureKind::LeadTooShort: {
        std::vector<std::uint8_t> image = makeFixture(FixtureKind::Benign);
        image.resize(40);
        return image;
    }
    case FixtureKind::BadLeadMagic:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{}, makeLead("demo-1.0-1.aarch64", 0,
                                                        5, 3, 0, false));
    case FixtureKind::BadLeadMajor:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{},
            makeLead("demo-1.0-1.aarch64", 0, 5, 2, 0));
    case FixtureKind::BadLeadMinor:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{},
            makeLead("demo-1.0-1.aarch64", 0, 5, 3, 1));
    case FixtureKind::BadLeadType:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{},
            makeLead("demo-1.0-1.aarch64", 9, 5, 3, 0));
    case FixtureKind::BadLeadSigType:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{},
            makeLead("demo-1.0-1.aarch64", 0, 6, 3, 0));
    case FixtureKind::LeadNameNoNul:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{},
            makeLead("unused", 0, 5, 3, 0, true, true));

    case FixtureKind::BadSigMagic:
    case FixtureKind::SigReservedNonZero:
    case FixtureKind::BadMainMagic:
    case FixtureKind::MainTruncated: {
        BuiltHeader mainBuilt = buildHeader(benignMainEntries());
        BuiltHeader sigBuilt =
            buildHeader(buildSigEntries(mainBuilt.bytes, SigOptions{}));
        std::vector<std::uint8_t> image =
            assembleRpm(makeLead(), sigBuilt.bytes, mainBuilt.bytes, payload);
        const std::size_t mainOffset = alignTo8(96 + sigBuilt.bytes.size());
        if (kind == FixtureKind::BadSigMagic) {
            image[96] = 0x00;
        } else if (kind == FixtureKind::SigReservedNonZero) {
            image[96 + 4] = 0x01;
        } else if (kind == FixtureKind::BadMainMagic) {
            image[mainOffset] = 0x00;
        } else {
            image.resize(mainOffset + 8);
        }
        return image;
    }

    case FixtureKind::RegionSmuggle: {
        std::vector<Entry> meta = benignMainMeta();
        meta.push_back(Entry{9999, kTypeBin, 4, kAutoOffset,
                            {0xDE, 0xAD, 0xBE, 0xEF}});
        std::vector<Entry> main;
        // The original (pre-smuggle) header had 9 entries => ril=9, but the
        // serialized header now contains 10 index entries.
        main.push_back(Entry{63, kTypeBin, 16, kAutoOffset,
                             trailerRecord(63, kTypeBin, -9 * 16, 16)});
        main.insert(main.end(), std::make_move_iterator(meta.begin()),
                    std::make_move_iterator(meta.end()));
        return packageFromMainEntries(std::move(main));
    }

    case FixtureKind::RegionPositiveOffset: {
        std::vector<Entry> main = benignMainEntries();
        main[0].data = trailerRecord(63, kTypeBin, +16, 16);
        return packageFromMainEntries(std::move(main));
    }
    case FixtureKind::RegionBadTrailerTag: {
        std::vector<Entry> main = benignMainEntries();
        main[0].data = trailerRecord(64, kTypeBin, -9 * 16, 16);
        return packageFromMainEntries(std::move(main));
    }
    case FixtureKind::RegionBadTrailerType: {
        std::vector<Entry> main = benignMainEntries();
        main[0].data = trailerRecord(63, kTypeInt32, -9 * 16, 16);
        return packageFromMainEntries(std::move(main));
    }
    case FixtureKind::RegionBadTrailerLength: {
        std::vector<Entry> main = benignMainEntries();
        main[0].data = trailerRecord(63, kTypeBin, -9 * 16, 8);
        return packageFromMainEntries(std::move(main));
    }
    case FixtureKind::RegionTrailerOob: {
        std::vector<Entry> main;
        // count=16 but the builder pool only accounts for the empty data and
        // the explicit offset 1000 => the 16-byte trailer escapes hsize.
        main.push_back(Entry{63, kTypeBin, 16, 1000, {}});
        std::vector<Entry> meta = benignMainMeta();
        main.insert(main.end(), std::make_move_iterator(meta.begin()),
                    std::make_move_iterator(meta.end()));
        return packageFromMainEntries(std::move(main));
    }
    case FixtureKind::RegionDuplicateTag: {
        std::vector<Entry> main;
        main.push_back(regionEntry(63, 10));
        main.push_back(regionEntry(63, 10));
        std::vector<Entry> meta = benignMainMeta();
        main.insert(main.end(), std::make_move_iterator(meta.begin()),
                    std::make_move_iterator(meta.end()));
        return packageFromMainEntries(std::move(main));
    }

    case FixtureKind::IndexOverlap: {
        std::vector<Entry> main;
        main.push_back(Entry{2001, kTypeInt32, 4, 0,
                             std::vector<std::uint8_t>(16, 0)});
        main.push_back(Entry{2002, kTypeInt32, 1, 8, be32(0x12345678u)});
        return packageFromMainEntries(std::move(main));
    }
    case FixtureKind::MisalignedInt16:
        return packageFromMainEntries(
            std::vector<Entry>{Entry{2003, kTypeInt16, 1, 511, be16(0x1234)}});
    case FixtureKind::MisalignedInt32:
        return packageFromMainEntries(
            std::vector<Entry>{Entry{2004, kTypeInt32, 1, 513, be32(0x12345678u)}});
    case FixtureKind::MisalignedInt64:
        return packageFromMainEntries(
            std::vector<Entry>{Entry{2005, kTypeInt64, 1, 522, be64(0x0123456789abcdefULL)}});

    case FixtureKind::StringUnterminated: {
        std::vector<Entry> meta;
        meta.push_back(Entry{1000, kTypeString, 1, kAutoOffset, cstring("x")});
        // count=2: first string "a" is terminated, second "zzzz" runs out.
        meta.push_back(Entry{2006, kTypeStringArray, 2, kAutoOffset,
                            std::vector<std::uint8_t>{'a', 0, 'z', 'z', 'z', 'z'}});
        return packageFromMainEntries(withRegion(63, std::move(meta)));
    }

    case FixtureKind::DirIndexOob:
        return packageFromMainEntries(fileTableMain(
            {0, 7}, {"a", "b"}, {"/usr/", "/etc/"}, {1, 2},
            {0100644, 0100644}));
    case FixtureKind::FileTableCountMismatch:
        return packageFromMainEntries(fileTableMain(
            {0, 1}, {"a", "b"}, {"/usr/", "/etc/", "/extra/"}, {1, 2},
            {0100644, 0100644}));
    case FixtureKind::PathTraversal:
        return packageFromMainEntries(fileTableMain(
            {0}, {"../../../etc/passwd"}, {"/opt/demo/"}, {5}, {0100644}));
    case FixtureKind::EmptyBasename:
        return packageFromMainEntries(
            fileTableMain({0}, {""}, {"/opt/demo/"}, {5}, {0100644}));
    case FixtureKind::PathNotAbsolute:
        return packageFromMainEntries(
            fileTableMain({0}, {"hello.txt"}, {"opt/demo/"}, {5}, {0100644}));
    case FixtureKind::DuplicatePath:
        return packageFromMainEntries(fileTableMain(
            {0, 0}, {"a.txt", "a.txt"}, {"/x/", "/x/"}, {1, 2},
            {0100644, 0100644}));
    case FixtureKind::FileSizeOverflow:
        return packageFromMainEntries(fileTableMain(
            {0, 1}, {"f1", "f2"}, {"/a/", "/b/"},
            {std::numeric_limits<std::uint64_t>::max(), 1},
            {0100644, 0100644}, true));

    case FixtureKind::SigSizeMismatch:
        return packageFromMainEntries(
            benignMainEntries(),
            SigOptions{SigOptions::ShaMode::Correct, true, true, 65, 64});
    case FixtureKind::PayloadSizeMismatch:
        return packageFromMainEntries(
            benignMainEntries(),
            SigOptions{SigOptions::ShaMode::Correct, true, true, 64, 999});

    case FixtureKind::ShaTamperTag:
        return packageFromMainEntries(
            benignMainEntries(),
            SigOptions{SigOptions::ShaMode::TamperHex});
    case FixtureKind::ShaMalformed:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{SigOptions::ShaMode::Malformed});
    case FixtureKind::ShaMissing:
        return packageFromMainEntries(
            benignMainEntries(), SigOptions{SigOptions::ShaMode::Omit});
    case FixtureKind::ShaTamperHeader: {
        BuiltHeader mainBuilt = buildHeader(benignMainEntries());
        std::vector<std::uint8_t> mutatedMain = mainBuilt.bytes;
        mutatedMain.back() ^= 0xffu;  // flip a Main Header data byte
        BuiltHeader sigBuilt = buildHeader(
            buildSigEntries(mainBuilt.bytes, SigOptions{}));
        return assembleRpm(makeLead(), sigBuilt.bytes, mutatedMain, payload);
    }
    }
    return {};  // unreachable
}

}  // namespace rpmtest
