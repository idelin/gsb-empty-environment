// Header-only synthetic Mach-O fixture builder for the unit tests.
// It assembles a minimal but structurally consistent 64-bit little-endian
// Mach-O with LC_SEGMENT_64 commands, one LC_DYLD_CHAINED_FIXUPS command and
// a fully populated dyld_chained_fixups blob (header + imports + symbols +
// starts image + per-segment starts records + page_start arrays), and writes
// caller-supplied 64-bit chain words into the segment file pages.

#ifndef GSB_TEST_MACHO_FIXTURE_HPP
#define GSB_TEST_MACHO_FIXTURE_HPP

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>

namespace gsb::chained_audit::test {

inline void fxPut16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off + 0] = static_cast<uint8_t>(v & 0xff);
    b[off + 1] = static_cast<uint8_t>((v >> 8) & 0xff);
}
inline void fxPut32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    fxPut16(b, off, static_cast<uint16_t>(v & 0xffff));
    fxPut16(b, off + 2, static_cast<uint16_t>((v >> 16) & 0xffff));
}
inline void fxPut64(std::vector<uint8_t>& b, size_t off, uint64_t v) {
    fxPut32(b, off, static_cast<uint32_t>(v & 0xffffffffu));
    fxPut32(b, off + 4, static_cast<uint32_t>((v >> 32) & 0xffffffffu));
}

inline void fxAppend16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xff));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
}
inline void fxAppend32(std::vector<uint8_t>& b, uint32_t v) {
    fxAppend16(b, static_cast<uint16_t>(v & 0xffff));
    fxAppend16(b, static_cast<uint16_t>((v >> 16) & 0xffff));
}
inline void fxAppend64(std::vector<uint8_t>& b, uint64_t v) {
    fxAppend32(b, static_cast<uint32_t>(v & 0xffffffffu));
    fxAppend32(b, static_cast<uint32_t>((v >> 32) & 0xffffffffu));
}

struct SegSpec {
    std::string name;
    uint64_t vm = 0;
    uint64_t vmsz = 0x1000;
    uint64_t fo = 0;
    uint64_t fsz = 0x1000;
    uint32_t maxprot = 7;
    uint32_t initprot = 3;
    uint32_t nsects = 0;
};

struct ImportSpec {
    uint32_t libOrdinal = 1;
    bool weak = false;
    std::string name = "_sym";
    int64_t addend = 0;
    bool truncateName = false;
    uint32_t explicitNameOffset = 0; // 0 => auto-assign; set to override
    bool useExplicitNameOffset = false;
};

struct SlotSpec {
    uint32_t pageOffset = 0; // Byte offset inside the page.
    uint64_t word = 0;       // Raw 64-bit chain word to write.
};

struct PageSpec {
    uint32_t segIndex = 2;
    uint32_t pageSize = 0x1000;
    uint16_t pointerFormat = 6; // current-SDK DYLD_CHAINED_PTR_64_OFFSET
    std::vector<uint16_t> pageStarts = {0};
    std::vector<SlotSpec> slots; // Written on page 0 at seg.fo + pageOffset.
};

struct FixtureSpec {
    uint32_t cputype = 0x01000007u; // CPU_TYPE_X86_64
    uint32_t cpusubtype = 3;
    uint32_t filetype = 2;          // MH_EXECUTE
    std::vector<SegSpec> segs;
    uint32_t blobOff = 0x2000;
    uint32_t importsFormat = 1;     // 1 / 2 / 3
    std::vector<ImportSpec> imports;
    std::vector<PageSpec> pages;
    uint32_t fixupsVersion = 0;
};

struct PageMap {
    uint32_t startsRecordRel = 0; // Offset of dyld_chained_starts_in_segment in blob.
    uint32_t pageStartArrayFileOff = 0;
    uint64_t pageFileBase = 0;
    std::vector<uint64_t> slotFileOffs;
};

struct BuiltFixture {
    std::vector<uint8_t> data;
    uint32_t blobOff = 0;
    uint32_t blobSize = 0;
    uint32_t headerFileOff = 0;
    uint32_t startsImageFileOff = 0;
    uint32_t importsFileOff = 0;
    uint32_t symbolsFileOff = 0;
    uint32_t fixupsCmdFileOff = 0;
    std::vector<uint32_t> importEntryFileOff;
    std::vector<PageMap> pageMaps;
};

inline BuiltFixture buildFixture(const FixtureSpec& spec) {
    BuiltFixture fx;
    fx.blobOff = spec.blobOff;

    // --- Symbol pool (name offsets must be known before import words) ------
    std::vector<uint8_t> symPool;
    symPool.push_back(0); // pool offset 0 is the unused NUL byte
    std::vector<uint32_t> nameOffsets(spec.imports.size(), 0);
    for (size_t i = 0; i < spec.imports.size(); ++i) {
        const ImportSpec& imp = spec.imports[i];
        if (imp.useExplicitNameOffset) {
            nameOffsets[i] = imp.explicitNameOffset;
        } else {
            nameOffsets[i] = static_cast<uint32_t>(symPool.size());
        }
        symPool.insert(symPool.end(), imp.name.data(), imp.name.data() + imp.name.size());
        if (!imp.truncateName) symPool.push_back(0);
    }

    // --- Chain-data blob ---------------------------------------------------
    std::vector<uint8_t> blob(28, 0); // dyld_chained_fixups_header
    while (blob.size() < 32) blob.push_back(0);
    const uint32_t startsOffset = 32;
    const uint32_t segCount = static_cast<uint32_t>(spec.segs.size());

    fxAppend32(blob, segCount);
    const size_t segInfoArrayPos = blob.size();
    for (uint32_t i = 0; i < segCount; ++i) fxAppend32(blob, 0);

    std::vector<uint32_t> segInfoOffsets(segCount, 0);

    for (const PageSpec& page : spec.pages) {
        PageMap pm;
        pm.startsRecordRel = static_cast<uint32_t>(blob.size());
        const uint32_t pageCount = static_cast<uint32_t>(page.pageStarts.size());
        const uint32_t recordSize = 22u + 2u * pageCount;

        fxAppend32(blob, recordSize);
        fxAppend16(blob, static_cast<uint16_t>(page.pageSize));
        fxAppend16(blob, page.pointerFormat);
        const SegSpec& targetSeg = spec.segs[page.segIndex];
        fxAppend64(blob, targetSeg.fo); // segment_offset field
        fxAppend32(blob, 0);           // max_valid_pointer
        fxAppend16(blob, static_cast<uint16_t>(pageCount));
        pm.pageStartArrayFileOff = fx.blobOff + blob.size();
        for (uint16_t ps : page.pageStarts) fxAppend16(blob, ps);

        segInfoOffsets[page.segIndex] = pm.startsRecordRel - startsOffset;
        pm.pageFileBase = targetSeg.fo;
        fx.pageMaps.push_back(pm);
    }

    for (uint32_t i = 0; i < segCount; ++i) {
        fxPut32(blob, segInfoArrayPos + 4 * i, segInfoOffsets[i]);
    }

    while (blob.size() % 4 != 0) blob.push_back(0);
    const uint32_t importsOffset = static_cast<uint32_t>(blob.size());
    fx.importsFileOff = fx.blobOff + importsOffset;

    for (size_t i = 0; i < spec.imports.size(); ++i) {
        const ImportSpec& imp = spec.imports[i];
        fx.importEntryFileOff.push_back(fx.blobOff + static_cast<uint32_t>(blob.size()));
        if (spec.importsFormat == 3) {
            uint64_t word0 = (static_cast<uint64_t>(imp.libOrdinal & 0xffffu)) |
                             (static_cast<uint64_t>(imp.weak ? 1u : 0u) << 16) |
                             (static_cast<uint64_t>(nameOffsets[i]) << 32);
            fxAppend64(blob, word0);
            fxAppend64(blob, static_cast<uint64_t>(imp.addend));
        } else {
            uint32_t word0 = (imp.libOrdinal & 0xffu) |
                              (static_cast<uint32_t>(imp.weak ? 1u : 0u) << 8) |
                              ((nameOffsets[i] & 0x7fffffu) << 9);
            fxAppend32(blob, word0);
            if (spec.importsFormat == 2) {
                fxAppend32(blob, static_cast<uint32_t>(static_cast<int32_t>(imp.addend)));
            }
        }
    }

    const uint32_t symbolsOffset = static_cast<uint32_t>(blob.size());
    fx.symbolsFileOff = fx.blobOff + symbolsOffset;
    blob.insert(blob.end(), symPool.begin(), symPool.end());

    fxPut32(blob, 0, spec.fixupsVersion);
    fxPut32(blob, 4, startsOffset);
    fxPut32(blob, 8, importsOffset);
    fxPut32(blob, 12, symbolsOffset);
    fxPut32(blob, 16, static_cast<uint32_t>(spec.imports.size()));
    fxPut32(blob, 20, spec.importsFormat);
    fxPut32(blob, 24, 0); // symbols_format = uncompressed

    fx.blobSize = static_cast<uint32_t>(blob.size());

    // --- File assembly -----------------------------------------------------
    uint64_t fileSize = static_cast<uint64_t>(fx.blobOff) + fx.blobSize;
    for (const SegSpec& seg : spec.segs) {
        fileSize = std::max(fileSize, seg.fo + seg.fsz);
    }
    const uint32_t cmdBytes = 72u * static_cast<uint32_t>(spec.segs.size()) + 16u;
    fileSize = std::max(fileSize, static_cast<uint64_t>(32) + cmdBytes);

    fx.data.assign(static_cast<size_t>(fileSize), 0);
    fx.headerFileOff = 0;
    fx.startsImageFileOff = fx.blobOff + startsOffset;
    fx.fixupsCmdFileOff = 32 + 72 * static_cast<uint32_t>(spec.segs.size());

    // mach_header_64
    fxPut32(fx.data, 0, 0xfeedfacfu); // MH_MAGIC_64
    fxPut32(fx.data, 4, spec.cputype);
    fxPut32(fx.data, 8, spec.cpusubtype);
    fxPut32(fx.data, 12, spec.filetype);
    fxPut32(fx.data, 16, static_cast<uint32_t>(spec.segs.size()) + 1u);
    fxPut32(fx.data, 20, cmdBytes);
    fxPut32(fx.data, 24, 0); // flags
    fxPut32(fx.data, 28, 0); // reserved

    // LC_SEGMENT_64 commands
    size_t cmdOff = 32;
    for (const SegSpec& seg : spec.segs) {
        fxPut32(fx.data, cmdOff + 0, 0x19u);
        fxPut32(fx.data, cmdOff + 4, 72u);
        std::memcpy(fx.data.data() + cmdOff + 8, seg.name.data(),
                    std::min<size_t>(16, seg.name.size()));
        fxPut64(fx.data, cmdOff + 24, seg.vm);
        fxPut64(fx.data, cmdOff + 32, seg.vmsz);
        fxPut64(fx.data, cmdOff + 40, seg.fo);
        fxPut64(fx.data, cmdOff + 48, seg.fsz);
        fxPut32(fx.data, cmdOff + 56, seg.maxprot);
        fxPut32(fx.data, cmdOff + 60, seg.initprot);
        fxPut32(fx.data, cmdOff + 64, seg.nsects);
        fxPut32(fx.data, cmdOff + 68, 0); // flags
        cmdOff += 72;
    }

    // LC_DYLD_CHAINED_FIXUPS
    fxPut32(fx.data, cmdOff + 0, 0x80000034u);
    fxPut32(fx.data, cmdOff + 4, 16u);
    fxPut32(fx.data, cmdOff + 8, fx.blobOff);
    fxPut32(fx.data, cmdOff + 12, fx.blobSize);

    // Chain-data blob
    std::memcpy(fx.data.data() + fx.blobOff, blob.data(), blob.size());

    // Chain words in segment pages
    for (size_t pi = 0; pi < spec.pages.size(); ++pi) {
        const PageSpec& page = spec.pages[pi];
        const SegSpec& seg = spec.segs[page.segIndex];
        PageMap& pm = fx.pageMaps[pi];
        for (const SlotSpec& slot : page.slots) {
            uint64_t fileOff = seg.fo + slot.pageOffset; // page index 0
            fxPut64(fx.data, static_cast<size_t>(fileOff), slot.word);
            pm.slotFileOffs.push_back(fileOff);
        }
    }

    return fx;
}

// --- Chain word encoders (mirror mach-o/fixup-chains.h bit layouts) -------

// DYLD_CHAINED_PTR_64 / _64_OFFSET: bind bit 63, next 12 bits at [51..62],
// stride 4; bind ordinal [0..23], 8-bit addend at [24..31]; rebase target
// is 36 low bits plus high8 at [36..43].
inline uint64_t p64Bind(uint32_t ordinal, uint32_t next, uint8_t addend8 = 0) {
    return (1ULL << 63) | (static_cast<uint64_t>(next & 0xfff) << 51) |
           (static_cast<uint64_t>(addend8) << 24) | (ordinal & 0xffffffu);
}
inline uint64_t p64Rebase(uint64_t target44, uint32_t next) {
    return (static_cast<uint64_t>(next & 0xfff) << 51) |
           (target44 & ((1ULL << 36) - 1)) |
           (((target44 >> 36) & 0xffULL) << 36);
}

// DYLD_CHAINED_PTR_ARM64E (plain): bind bit 62, auth bit 63, next 11 bits at
// [51..61], stride 8; bind ordinal 16 bits + signed 19-bit addend at [32..50];
// rebase target 43 bits + high8 at [43..50] (full VM address).
inline uint64_t armBind(uint16_t ordinal, uint32_t next, int32_t addend19 = 0) {
    uint64_t a = static_cast<uint64_t>(addend19) & 0x7ffffULL;
    return (1ULL << 62) | (static_cast<uint64_t>(next & 0x7ff) << 51) |
           (a << 32) | (ordinal & 0xffffu);
}
inline uint64_t armRebaseVm(uint64_t target51, uint32_t next) {
    return (static_cast<uint64_t>(next & 0x7ff) << 51) |
           (target51 & ((1ULL << 43) - 1)) |
           (((target51 >> 43) & 0xffULL) << 43);
}
// Authenticated arm64e rebase: 32-bit image-relative runtime offset plus
// diversity/addrDiv/key and the same next/bind/auth tail.
inline uint64_t armAuthRebaseOffset(uint32_t runtimeOffset32, uint32_t next,
                                    uint16_t diversity = 0, uint8_t key = 0,
                                    bool addrDiv = false) {
    return (1ULL << 63) | (static_cast<uint64_t>(next & 0x7ff) << 51) |
           (static_cast<uint64_t>(key & 0x3) << 49) |
           (addrDiv ? (1ULL << 48) : 0) |
           (static_cast<uint64_t>(diversity) << 32) |
           static_cast<uint64_t>(runtimeOffset32);
}
// Authenticated arm64e bind (16-bit ordinal, PAC metadata).
inline uint64_t armAuthBind(uint16_t ordinal, uint32_t next, uint16_t diversity = 0,
                            uint8_t key = 0, bool addrDiv = false) {
    return (1ULL << 63) | (1ULL << 62) |
           (static_cast<uint64_t>(next & 0x7ff) << 51) |
           (static_cast<uint64_t>(key & 0x3) << 49) |
           (addrDiv ? (1ULL << 48) : 0) |
           (static_cast<uint64_t>(diversity) << 32) |
           (ordinal & 0xffffu);
}

} // namespace gsb::chained_audit::test

#endif // GSB_TEST_MACHO_FIXTURE_HPP
