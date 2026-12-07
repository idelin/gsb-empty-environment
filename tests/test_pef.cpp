// Unit tests for pef_security.  Self-contained minimal harness (no external
// test framework; the library is pure C++17 standard library).

#include "pef_security/pef.hpp"
#include "pef_fixture.hpp"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace pef;
using namespace pef_test;

namespace {

int g_checks = 0;
int g_failures = 0;
const char* g_currentTest = "";

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            ++g_failures;                                                                \
            std::cerr << "  CHECK failed: " #cond " at " << __FILE__ << ":" << __LINE__ \
                      << " in " << g_currentTest << '\n';                                 \
        }                                                                                \
    } while (0)

bool hasCode(const ScanResult& result, AlertCode code) {
    return result.find(code) != nullptr;
}

std::vector<std::uint8_t> repeatedByte(std::size_t count, std::uint8_t value) {
    return std::vector<std::uint8_t>(count, value);
}

// Build the known-good image described in pef_fixture usage:
// sections = [Code(0), UnpackedData(1, reloc target), PIData(2), Constant(3),
//             Loader(4)] with one import library / two symbols and two sane
// relocation streams (one with SmRepeat, one with LgRepeat).
BuiltImage makeStandardImage() {
    std::vector<std::uint8_t> pid = pidZero(4);
    const std::vector<std::uint8_t> blockData = {0xAA, 0xBB, 0xCC, 0xDD};
    const std::vector<std::uint8_t> pattern = {0x11, 0x22};
    const std::vector<std::uint8_t> custom = {0x7E, 0x7F};
    auto block = pidBlock(blockData);
    auto repeat = pidRepeat(2, 2, pattern);
    auto interleaveZero = pidInterleaveZero(2, 1, 2, custom);
    pid.insert(pid.end(), block.begin(), block.end());
    pid.insert(pid.end(), repeat.begin(), repeat.end());
    pid.insert(pid.end(), interleaveZero.begin(), interleaveZero.end());

    LoaderSpec loader;
    loader.libraries.push_back(LoaderSpec::Library{"TestLib", 2, 0, 0});
    loader.symbols.push_back(LoaderSpec::Symbol{kPEFCodeSymbol, "symCode"});
    loader.symbols.push_back(LoaderSpec::Symbol{kPEFDataSymbol, "symData"});

    // Stream 0: exercises SetSectC, DDAT runs, SmByImport, LgByImport,
    // IncrPosition, SetPosition and a SmRepeat of the trailing DDAT chunk.
    std::vector<std::uint16_t> stream0 = {
        rcSmSetSectC(0),
        rcWithSkip(0, 2),
        rcSmByImport(0),
    };
    auto lgImport = rcLgByImport(1);
    stream0.insert(stream0.end(), lgImport.begin(), lgImport.end());
    stream0.push_back(rcIncrPosition(4));
    auto setPos = rcSetPosition(0x20);
    stream0.insert(stream0.end(), setPos.begin(), setPos.end());
    stream0.push_back(rcWithSkip(0, 1));  // block repeated by SmRepeat
    stream0.push_back(rcSmRepeat(1, 3));
    loader.streams.push_back(LoaderSpec::Stream{1, stream0});

    // Stream 1: a sane RelocLgRepeat around a single DDAT word relocation.
    std::vector<std::uint16_t> stream1 = {rcWithSkip(0, 1)};
    auto lgRepeat = rcLgRepeat(1, 4);
    stream1.insert(stream1.end(), lgRepeat.begin(), lgRepeat.end());
    loader.streams.push_back(LoaderSpec::Stream{1, stream1});

    BuiltLoader builtLoader = buildLoader(loader);

    SectionSpec code;
    code.kind = kSectionCode;
    code.alignment = 4;
    code.totalSize = 64;
    code.unpackedSize = 64;
    code.data = repeatedByte(64, 0x60);

    SectionSpec data;
    data.kind = kSectionUnpackedData;
    data.alignment = 4;
    data.totalSize = 128;
    data.unpackedSize = 128;
    data.data = repeatedByte(128, 0x00);

    SectionSpec pidSection;
    pidSection.kind = kSectionPackedData;
    pidSection.alignment = 2;
    pidSection.totalSize = 64;
    pidSection.unpackedSize = 20;  // Exact expanded size of `pid`.
    pidSection.data = pid;

    SectionSpec constant;
    constant.kind = kSectionConstant;
    constant.alignment = 2;
    constant.totalSize = 16;
    constant.unpackedSize = 16;
    constant.data = repeatedByte(16, 0x0F);

    SectionSpec loaderSection;
    loaderSection.kind = kSectionLoader;
    loaderSection.alignment = 2;
    loaderSection.totalSize = static_cast<std::uint32_t>(builtLoader.bytes.size());
    loaderSection.unpackedSize = loaderSection.totalSize;
    loaderSection.data = builtLoader.bytes;

    return assembleImage({code, data, pidSection, constant, loaderSection},
                         kArchPpc, 1, 4);
}

// ---------------------------------------------------------------------------
// Positive control: a well-formed image must produce zero error findings and
// the relocation VM must complete with the expected simulated write counts.
// ---------------------------------------------------------------------------
void test_valid_image_is_clean() {
    BuiltImage image = makeStandardImage();
    ScanResult result = scanPeF(image.bytes);
    if (!result.alerts.empty()) std::cout << result.report();
    CHECK(result.alerts.empty());
    CHECK(result.safeToLoad());
    CHECK(result.magicRecognized && result.headerParsed);
    CHECK(result.container.sectionCount == 5);
    CHECK(result.container.instantiatedSectionCount == 4);
    CHECK(result.container.architecture == kArchPpc);
    CHECK(result.container.formatVersion == 1);
    CHECK(result.container.loader.present);
    CHECK(result.container.loader.sectionIndex == 4);
    CHECK(result.container.loader.importedLibraryCount == 1);
    CHECK(result.container.loader.totalImportedSymbolCount == 2);
    CHECK(result.container.loader.relocSectionCount == 2);
    CHECK(result.container.loader.libraries.size() == 1);
    CHECK(result.container.loader.symbols.size() == 2);
    CHECK(result.container.loader.relocHeaders.size() == 2);
    CHECK(result.container.loader.relocStats.size() == 2);
    if (result.container.loader.relocStats.size() == 2) {
        const RelocStreamStats& s0 = result.container.loader.relocStats[0];
        const RelocStreamStats& s1 = result.container.loader.relocStats[1];
        CHECK(s0.completed);
        CHECK(s0.writeActions == 8);
        CHECK(s0.repeatReplays == 3);
        CHECK(s1.completed);
        CHECK(s1.writeActions == 5);
        CHECK(s1.repeatReplays == 4);
    }

    // The public vector overload and JSON/报告 must work.
    ScanResult vectorResult = scanPeF(image.bytes);
    CHECK(vectorResult.safeToLoad());
    const std::string json = result.toJson();
    CHECK(json.find("\"safeToLoad\":true") != std::string::npos);
    CHECK(json.find("\"alerts\":[]") != std::string::npos);
    CHECK(result.report().find("No structural") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Required coverage 1: section container-file interval overlap.
// ---------------------------------------------------------------------------
void test_section_overlap_detected() {
    SectionSpec a;
    a.kind = kSectionConstant;
    a.alignment = 2;
    a.totalSize = 32;
    a.unpackedSize = 32;
    a.data = repeatedByte(32, 0x11);
    SectionSpec b = a;
    b.data = repeatedByte(32, 0x22);
    SectionSpec c = a;
    c.data = repeatedByte(32, 0x33);

    BuiltImage image = assembleImage({a, b, c});

    // Shift section 1's raw interval 8 bytes into section 0's interval.
    const std::size_t sh1 = image.sectionHeaderOffset(1);
    putBe32(image.bytes, sh1 + 20,
            static_cast<std::uint32_t>(image.sectionDataOffset(0) + 8));

    ScanResult result = scanPeF(image.bytes);
    const Alert* overlap = result.find(AlertCode::SectionOverlap);
    CHECK(overlap != nullptr);
    if (overlap) {
        CHECK(overlap->sectionIndex == 0);
        CHECK(overlap->detail == 24);  // 32 - 8 overlap bytes
        CHECK(overlap->message.find("sections 0") != std::string::npos);
        CHECK(overlap->message.find("and 1") != std::string::npos);
    }
    CHECK(!result.safeToLoad());
}

void test_section_range_overflow_and_oob() {
    SectionSpec section;
    section.kind = kSectionConstant;
    section.alignment = 2;
    section.totalSize = 64;
    section.unpackedSize = 64;
    section.data = repeatedByte(64, 0x44);
    BuiltImage image = assembleImage({section});

    const std::size_t sh = image.sectionHeaderOffset(0);
    putBe32(image.bytes, sh + 16, 0x00000040u);   // packedSize = 64
    putBe32(image.bytes, sh + 20, 0xFFFFFFF0u);   // offset + size wraps u32

    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::SectionRangeIntegerOverflow));
    CHECK(hasCode(result, AlertCode::SectionRangeOutOfFile));
    CHECK(!result.safeToLoad());
}

void test_size_invariant_violations() {
    SectionSpec packedTooBig;
    packedTooBig.kind = kSectionPIData;
    packedTooBig.alignment = 2;
    packedTooBig.totalSize = 16;
    packedTooBig.unpackedSize = 8;
    packedTooBig.data = {0x00};
    packedTooBig.packedSizeOverride = 64;  // packed > unpacked

    SectionSpec unpackedTooBig;
    unpackedTooBig.kind = kSectionConstant;
    unpackedTooBig.alignment = 2;
    unpackedTooBig.totalSize = 16;
    unpackedTooBig.unpackedSize = 32;  // unpacked > total
    unpackedTooBig.data = repeatedByte(16, 0x01);

    BuiltImage image = assembleImage({packedTooBig, unpackedTooBig});
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::PackedSizeExceedsUnpacked));
    CHECK(hasCode(result, AlertCode::UnpackedSizeExceedsTotal));
}

// ---------------------------------------------------------------------------
// Permission / W^X checks.
// ---------------------------------------------------------------------------
void test_writable_executable_permission_violation() {
    SectionSpec execData;
    execData.kind = kSectionExecData;  // Intermixed code + writeable data = RWX
    execData.alignment = 4;
    execData.totalSize = 32;
    execData.unpackedSize = 32;
    execData.data = repeatedByte(32, 0x55);
    BuiltImage imageA = assembleImage({execData});
    ScanResult resultA = scanPeF(imageA.bytes);
    CHECK(hasCode(resultA, AlertCode::WritableExecutableSection));

    SectionSpec codeWithWriteShare;
    codeWithWriteShare.kind = kSectionCode;
    codeWithWriteShare.shareKind = kSectionShareProcess;  // writable share marker
    codeWithWriteShare.alignment = 4;
    codeWithWriteShare.totalSize = 32;
    codeWithWriteShare.unpackedSize = 32;
    codeWithWriteShare.data = repeatedByte(32, 0x66);
    BuiltImage imageB = assembleImage({codeWithWriteShare});
    ScanResult resultB = scanPeF(imageB.bytes);
    CHECK(hasCode(resultB, AlertCode::WritableExecutableSection));

    // A normal pure Code section with shareKind 0 must not be flagged.
    SectionSpec pureCode;
    pureCode.kind = kSectionCode;
    pureCode.alignment = 4;
    pureCode.totalSize = 32;
    pureCode.unpackedSize = 32;
    pureCode.data = repeatedByte(32, 0x77);
    BuiltImage imageC = assembleImage({pureCode});
    ScanResult resultC = scanPeF(imageC.bytes);
    CHECK(!hasCode(resultC, AlertCode::WritableExecutableSection));
}

// ---------------------------------------------------------------------------
// Required coverage 2: PIData out-of-bounds expansion / decompression bombs.
// ---------------------------------------------------------------------------
void test_pidata_expansion_byte_exact() {
    std::vector<std::uint8_t> stream = pidZero(4);
    auto block = pidBlock({0xAA, 0xBB, 0xCC, 0xDD});
    auto repeat = pidRepeat(2, 2, {0x11, 0x22});
    auto interleaveZero = pidInterleaveZero(2, 1, 2, {0x7E, 0x7F});
    stream.insert(stream.end(), block.begin(), block.end());
    stream.insert(stream.end(), repeat.begin(), repeat.end());
    stream.insert(stream.end(), interleaveZero.begin(), interleaveZero.end());

    const std::vector<std::uint8_t> expected = {
        0x00, 0x00, 0x00, 0x00,
        0xAA, 0xBB, 0xCC, 0xDD,
        0x11, 0x22, 0x11, 0x22,
        0x00, 0x00, 0x7E,
        0x00, 0x00, 0x7F,
        0x00, 0x00,
    };
    PidataExpandResult expanded = expandPidata(stream.data(), stream.size(), 20);
    CHECK(expanded.ok);
    CHECK(expanded.output == expected);
    CHECK(expanded.instructionsDecoded == 4);
}

void test_pidata_write_past_unpacked_boundary() {
    // Zero-fill 64 bytes into a section whose unpackedSize is only 8.
    std::vector<std::uint8_t> stream = pidZero(64);
    SectionSpec pidSection;
    pidSection.kind = kSectionPackedData;
    pidSection.alignment = 2;
    pidSection.totalSize = 64;
    pidSection.unpackedSize = 8;
    pidSection.data = stream;
    BuiltImage image = assembleImage({pidSection});

    ScanResult result = scanPeF(image.bytes);
    const Alert* overflow = result.find(AlertCode::PidataOutputExceedsUnpacked);
    CHECK(overflow != nullptr);
    if (overflow) CHECK(overflow->detail == 64);
    CHECK(!result.safeToLoad());
}

void test_pidata_interleave_out_of_bounds() {
    // interleaveRepeatBlockWithBlockCopy planning 2001 output bytes against a
    // 64-byte unpacked limit.
    const std::vector<std::uint8_t> customs = repeatedByte(1000, 0x5A);
    std::vector<std::uint8_t> stream =
        pidInterleaveCopy(1, 1, 1000, {0xCC}, customs);
    SectionSpec pidSection;
    pidSection.kind = kSectionPackedData;
    pidSection.alignment = 2;
    pidSection.totalSize = 4096;
    pidSection.unpackedSize = 64;
    pidSection.data = stream;
    BuiltImage image = assembleImage({pidSection});

    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::PidataOutputExceedsUnpacked));
}

void test_pidata_decompression_bomb() {
    // RepeatedBlock with ~1M repeats of a 4-byte pattern => ~4 MiB output
    // from a handful of compressed bytes.
    std::vector<std::uint8_t> stream =
        pidRepeat(4, 1u << 20, {0x01, 0x02, 0x03, 0x04});
    SectionSpec pidSection;
    pidSection.kind = kSectionPackedData;
    pidSection.alignment = 2;
    pidSection.totalSize = 0xFFFFFFFFu;
    pidSection.unpackedSize = 0xFFFFFFFFu;
    pidSection.data = stream;
    BuiltImage image = assembleImage({pidSection});

    ScanOptions options;
    options.maxPidataExpansion = 1u << 20;  // 1 MiB bomb cap
    ScanResult result = scanPeF(image.bytes, options);
    CHECK(hasCode(result, AlertCode::PidataBombDetected));
    CHECK(!result.safeToLoad());

    PidataExpandResult expanded =
        expandPidata(stream.data(), stream.size(), 0xFFFFFFFFu, options);
    CHECK(!expanded.ok);
    CHECK(!expanded.alerts.empty());
}

void test_pidata_truncated_and_unknown() {
    // blockCopy declares 100 literal bytes but only 5 are present.
    std::vector<std::uint8_t> truncated = {0x20, 0x64, 0x01, 0x02, 0x03, 0x04, 0x05};
    PidataExpandResult r1 = expandPidata(truncated.data(), truncated.size(), 4096);
    CHECK(!r1.ok);
    CHECK(!r1.alerts.empty());
    CHECK(r1.alerts[0].code == AlertCode::PidataTruncatedLiteralData);

    // Opcode 7 is not defined for PIData.
    std::vector<std::uint8_t> badOp = {0xE0};
    PidataExpandResult r2 = expandPidata(badOp.data(), badOp.size(), 4096);
    CHECK(!r2.ok);
    CHECK(r2.alerts[0].code == AlertCode::PidataUnknownOpcode);
}

// ---------------------------------------------------------------------------
// Required coverage 3: malformed relocation bytecode interception.
// ---------------------------------------------------------------------------
BuiltImage makeRelocImage(const std::vector<LoaderSpec::Stream>& streams,
                          std::uint32_t dataTotalSize = 64,
                          std::uint32_t symbolCount = 2) {
    LoaderSpec loader;
    loader.symbols.resize(symbolCount);
    for (std::uint32_t i = 0; i < symbolCount; ++i) {
        loader.symbols[i] =
            LoaderSpec::Symbol{kPEFDataSymbol, "sym" + std::to_string(i)};
    }
    loader.streams = streams;
    BuiltLoader built = buildLoader(loader);

    SectionSpec data;
    data.kind = kSectionUnpackedData;
    data.alignment = 4;
    data.totalSize = dataTotalSize;
    data.unpackedSize = dataTotalSize;
    // The relocation VM bounds writes against the header-declared totalSize,
    // not the raw container payload, so a tiny payload is sufficient even when
    // the declared section extent is huge (budget tests).
    data.data = {0x00, 0x00, 0x00, 0x00};

    SectionSpec loaderSection;
    loaderSection.kind = kSectionLoader;
    loaderSection.alignment = 2;
    loaderSection.totalSize = static_cast<std::uint32_t>(built.bytes.size());
    loaderSection.unpackedSize = loaderSection.totalSize;
    loaderSection.data = built.bytes;

    return assembleImage({data, loaderSection}, kArchPpc, 1, 1);
}

void test_reloc_unknown_opcode_blocked() {
    LoaderSpec::Stream stream;
    stream.targetSection = 0;
    stream.chunks = {0xFFFF};  // top 7 bits = 0x7F -> undefined opcode
    BuiltImage image = makeRelocImage({stream});
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::RelocUnknownOpcode));
    CHECK(!result.safeToLoad());
}

void test_reloc_section_index_out_of_range() {
    LoaderSpec::Stream small;
    small.targetSection = 0;
    small.chunks = {rcSmSetSectC(99)};  // only 2 sections exist

    LoaderSpec::Stream large;
    large.targetSection = 0;
    large.chunks = rcLgSetSectC(0x12345);  // 22-bit index, still out of range

    BuiltImage image = makeRelocImage({small, large});
    ScanResult result = scanPeF(image.bytes);
    CHECK(result.count(AlertCode::RelocSectionIndexOutOfRange) >= 2);
    const Alert* alert = result.find(AlertCode::RelocSectionIndexOutOfRange);
    CHECK(alert != nullptr);
    CHECK(alert->detail == 99 || alert->detail == 0x12345);
}

void test_reloc_import_index_out_of_range() {
    LoaderSpec::Stream small;
    small.targetSection = 0;
    small.chunks = {rcSmByImport(5)};  // 2 imported symbols

    LoaderSpec::Stream large;
    large.targetSection = 0;
    large.chunks = rcLgByImport(0x100000);

    BuiltImage image = makeRelocImage({small, large}, 64, /*symbolCount=*/2);
    ScanResult result = scanPeF(image.bytes);
    CHECK(result.count(AlertCode::RelocImportIndexOutOfRange) >= 2);
}

void test_reloc_write_offset_beyond_section() {
    // Target data section is only 4 bytes; skip 1 word then write 1 word at
    // cursor 4 -> the 4-byte write spans [4,8), outside the section.
    LoaderSpec::Stream writeOob;
    writeOob.targetSection = 0;
    writeOob.chunks = {rcWithSkip(1, 1)};

    LoaderSpec::Stream cursorOob;
    cursorOob.targetSection = 0;
    cursorOob.chunks = {rcIncrPosition(8)};

    BuiltImage image = makeRelocImage({writeOob, cursorOob}, /*dataTotalSize=*/4);
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::RelocWriteOutOfSection));
    CHECK(hasCode(result, AlertCode::RelocCursorOutOfSection));
}

void test_reloc_lgrepeat_budget_exhaustion() {
    // One DDAT word followed by RelocLgRepeat with the maximum 22-bit count.
    LoaderSpec::Stream stream;
    stream.targetSection = 0;
    stream.chunks = {rcWithSkip(0, 1)};
    auto repeat = rcLgRepeat(1, 0x003FFFFFu);
    stream.chunks.insert(stream.chunks.end(), repeat.begin(), repeat.end());

    BuiltImage image = makeRelocImage({stream}, /*dataTotalSize=*/0xFFFFFFFFu);
    ScanOptions options;
    options.maxRelocWriteActions = 500;
    options.maxRelocDecodeSteps = 200000;
    ScanResult result = scanPeF(image.bytes, options);
    if (!hasCode(result, AlertCode::RelocRepeatBudgetExhausted)) {
        std::cout << result.report();
    }
    CHECK(hasCode(result, AlertCode::RelocRepeatBudgetExhausted));
    CHECK(!result.safeToLoad());
}

void test_reloc_repeat_block_underflow() {
    // SmRepeat claiming a 16-chunk preceding block while standing at chunk 0.
    LoaderSpec::Stream stream;
    stream.targetSection = 0;
    stream.chunks = {rcSmRepeat(16, 1)};
    BuiltImage image = makeRelocImage({stream});
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::RelocRepeatBlockUnderflow));
}

void test_reloc_header_section_out_of_range() {
    LoaderSpec::Stream stream;
    stream.targetSection = 0;
    stream.headerSectionOverride = 99;  // Relocation header itself lies.
    stream.chunks = {rcWithSkip(0, 0)};
    BuiltImage image = makeRelocImage({stream});
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::RelocHeaderSectionOutOfRange));
}

void test_reloc_truncated_multichunk_instruction() {
    // Only the first chunk of a two-chunk RelocSetPosition is present.
    LoaderSpec::Stream stream;
    stream.targetSection = 0;
    const auto setPos = rcSetPosition(0x1000);
    stream.chunks.push_back(setPos[0]);
    BuiltImage image = makeRelocImage({stream});
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::RelocTruncatedInstruction));
}

void test_reloc_nested_repeat_rejected() {
    // Stream layout:
    //   idx0 D  : DDAT word relocation (the inner repeat's block)
    //   idx1 Rin: inner SmRepeat(c=1,r=1) repeating D  (valid at top level)
    //   idx2 Rout: outer SmRepeat(c=2,r=1) whose preceding 2-chunk block is
    //              [D, Rin]; replaying that block hits Rin at replay depth 1,
    //              which the spec forbids.
    LoaderSpec::Stream stream;
    stream.targetSection = 0;
    stream.chunks = {
        rcWithSkip(0, 1),
        rcSmRepeat(1, 1),
        rcSmRepeat(2, 1),
    };
    BuiltImage image = makeRelocImage({stream}, /*dataTotalSize=*/128);
    ScanResult result = scanPeF(image.bytes);
    CHECK(hasCode(result, AlertCode::RelocNestedRepeat));
    CHECK(!result.safeToLoad());
}

// ---------------------------------------------------------------------------
// Container header / magic / version handling.
// ---------------------------------------------------------------------------
void test_header_validation() {
    {
        std::vector<std::uint8_t> tiny(10, 0);
        ScanResult result = scanPeF(tiny);
        CHECK(hasCode(result, AlertCode::TruncatedContainerHeader));
        CHECK(!result.magicRecognized);
    }
    {
        BuiltImage image = makeStandardImage();
        image.bytes[0] = 'X';  // corrupt tag1
        ScanResult result = scanPeF(image.bytes);
        CHECK(hasCode(result, AlertCode::BadMagicTag1));
        CHECK(!result.magicRecognized);
    }
    {
        BuiltImage image = makeStandardImage();
        putBe32(image.bytes, 4, 0x78787878u);  // tag2 != 'peff'
        ScanResult result = scanPeF(image.bytes);
        CHECK(hasCode(result, AlertCode::BadMagicTag2));
    }
    {
        SectionSpec section;
        section.kind = kSectionConstant;
        section.alignment = 2;
        section.totalSize = 8;
        section.unpackedSize = 8;
        section.data = repeatedByte(8, 0x00);
        BuiltImage image = assembleImage({section}, kArchPpc, /*version=*/2);
        ScanResult result = scanPeF(image.bytes);
        CHECK(hasCode(result, AlertCode::UnsupportedFormatVersion));
    }
    {
        SectionSpec section;
        section.kind = kSectionConstant;
        section.alignment = 2;
        section.totalSize = 8;
        section.unpackedSize = 8;
        section.data = repeatedByte(8, 0x00);
        BuiltImage image = assembleImage({section}, 0x78787878u /*'xxxx'*/);
        ScanOptions warnOptions;
        ScanResult warned = scanPeF(image.bytes, warnOptions);
        CHECK(hasCode(warned, AlertCode::UnsupportedArchitecture));
        CHECK(warned.safeToLoad());  // Unknown arch is a warning by default.
        ScanOptions strictOptions;
        strictOptions.strictArchitecture = true;
        ScanResult strict = scanPeF(image.bytes, strictOptions);
        CHECK(!strict.safeToLoad());
    }
}

struct TestCase {
    const char* name;
    void (*fn)();
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"valid_image_is_clean", test_valid_image_is_clean},
        {"section_overlap_detected", test_section_overlap_detected},
        {"section_range_overflow_and_oob", test_section_range_overflow_and_oob},
        {"size_invariant_violations", test_size_invariant_violations},
        {"writable_executable_permission_violation",
         test_writable_executable_permission_violation},
        {"pidata_expansion_byte_exact", test_pidata_expansion_byte_exact},
        {"pidata_write_past_unpacked_boundary",
         test_pidata_write_past_unpacked_boundary},
        {"pidata_interleave_out_of_bounds", test_pidata_interleave_out_of_bounds},
        {"pidata_decompression_bomb", test_pidata_decompression_bomb},
        {"pidata_truncated_and_unknown", test_pidata_truncated_and_unknown},
        {"reloc_unknown_opcode_blocked", test_reloc_unknown_opcode_blocked},
        {"reloc_section_index_out_of_range", test_reloc_section_index_out_of_range},
        {"reloc_import_index_out_of_range", test_reloc_import_index_out_of_range},
        {"reloc_write_offset_beyond_section", test_reloc_write_offset_beyond_section},
        {"reloc_lgrepeat_budget_exhaustion", test_reloc_lgrepeat_budget_exhaustion},
        {"reloc_repeat_block_underflow", test_reloc_repeat_block_underflow},
        {"reloc_header_section_out_of_range", test_reloc_header_section_out_of_range},
        {"reloc_truncated_multichunk_instruction",
         test_reloc_truncated_multichunk_instruction},
        {"reloc_nested_repeat_rejected", test_reloc_nested_repeat_rejected},
        {"header_validation", test_header_validation},
    };

    int run = 0;
    for (const TestCase& test : tests) {
        g_currentTest = test.name;
        const int before = g_failures;
        std::cout << "[ RUN  ] " << test.name << '\n';
        test.fn();
        ++run;
        if (g_failures == before) {
            std::cout << "[  OK  ] " << test.name << '\n';
        } else {
            std::cout << "[ FAIL ] " << test.name << '\n';
        }
    }

    std::cout << "\npef_tests: " << run << " suites, " << g_checks << " checks, "
              << g_failures << " failed checks\n";
    return g_failures == 0 ? 0 : 1;
}
