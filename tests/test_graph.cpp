#include "fixture_builder.hpp"
#include "minitest.hpp"

#include "szguard/sevenzip_guard.hpp"

#include <cstdint>
#include <vector>

using namespace fix;
using szguard::IssueCode;
using szguard::Limits;
using szguard::Report;

namespace {

// Build a Header whose MainStreamsInfo contains the given blocks and a
// payload region of `payloadSize` bytes at relative offset 0.
BuiltArchive archiveWithSequence(const std::vector<std::vector<uint8_t>>& blocks,
                                uint64_t payloadSize = 64) {
    Archive archive;
    archive.addRegion(std::vector<uint8_t>(static_cast<size_t>(payloadSize),
                                           0x5A));
    const std::vector<uint8_t> sequence = buildSequence(blocks);
    const std::vector<uint8_t> header = buildHeader(sequence);
    return archive.finalize(header);
}

// Single-folder archive with explicit folder spec and pack sizes at Pos 0.
Report scanFolder(const FolderSpec& folder,
                  const std::vector<uint64_t>& packSizes,
                  const Limits& limits = Limits{},
                  uint64_t payloadBytes = 256) {
    Archive archive;
    uint64_t totalPack = 0;
    for (uint64_t size : packSizes) totalPack += size;
    archive.addRegion(std::vector<uint8_t>(
        static_cast<size_t>(payloadBytes > totalPack ? payloadBytes
                                                     : totalPack + 16),
        0x5A));
    const std::vector<uint8_t> pack = buildPackInfo(0, packSizes);
    const std::vector<uint8_t> unpack = buildUnpackInfo({folder});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    const std::vector<uint8_t> header = buildHeader(sequence);
    BuiltArchive built = archive.finalize(header);
    return scanBuilt(built, limits);
}

CoderSpec copyCoder() { return CoderSpec{{0x00}}; }

}  // namespace

TEST_CASE(graph_valid_linear_copy_chain_passes) {
    FolderSpec folder;
    folder.coders = {copyCoder(), copyCoder()};
    // Two simple coders -> totalOut=2 -> one BindPair: Out0 -> In1.
    folder.binds = {{/*in*/ 1, /*out*/ 0}};
    folder.unpackSizes = {10, 10};  // Intermediate + final output.

    Report report = scanFolder(folder, {10});
    if (!report.accepted) {
        for (const auto& issue : report.issues) {
            std::printf("    unexpected [%s] %s\n",
                         szguard::issueCodeName(issue.code),
                         issue.message.c_str());
        }
    }
    CHECK_TRUE(report.accepted);
    CHECK_EQ(report.folders.size(), 1u);
    CHECK_FALSE(report.folders[0].cyclic);
    CHECK_EQ(report.folders[0].bindCount, 1u);
}

TEST_CASE(graph_known_codec_ids_are_parsed) {
    FolderSpec folder;
    folder.coders = {
        CoderSpec{{0x03, 0x01, 0x01}},  // LZMA
    };
    folder.coders[0].properties = {0x5D, 0x00, 0x00, 0x01, 0x00};
    folder.unpackSizes = {42};
    Report report = scanFolder(folder, {17}, Limits{}, 64);
    CHECK_TRUE(report.accepted);
    CHECK_EQ(report.folders[0].coderCount, 1u);
}

TEST_CASE(graph_bind_cycle_detected) {
    FolderSpec folder;
    folder.coders = {copyCoder(), copyCoder(), copyCoder()};
    // totalOut=3 -> 2 binds.  Coders 1 and 2 form a closed loop:
    //   Out1 (coder1) -> In2 (coder2)
    //   Out2 (coder2) -> In1 (coder1)
    // Coder 0 is fed by the single implicit packed input In0.
    folder.binds = {{2, 1}, {1, 2}};
    folder.unpackSizes = {10, 10, 10};

    Report report = scanFolder(folder, {10});
    CHECK(report.hasError(IssueCode::CoderCycle));
    CHECK_EQ(report.folders.size(), 1u);
    CHECK_TRUE(report.folders[0].cyclic);
}

TEST_CASE(graph_duplicate_bind_in_index_detected) {
    FolderSpec folder;
    folder.coders = {copyCoder(), copyCoder(), copyCoder()};
    folder.binds = {{1, 0}, {1, 1}};  // Same InIndex 1 twice.
    folder.unpackSizes = {10, 10, 10};
    Report report = scanFolder(folder, {10});
    CHECK(report.hasError(IssueCode::DuplicateBindEndpoint));
}

TEST_CASE(graph_duplicate_bind_out_index_detected) {
    FolderSpec folder;
    folder.coders = {copyCoder(), copyCoder(), copyCoder()};
    folder.binds = {{0, 0}, {1, 0}};  // Same OutIndex 0 twice.
    folder.unpackSizes = {10, 10, 10};
    Report report = scanFolder(folder, {10});
    CHECK(report.hasError(IssueCode::DuplicateBindEndpoint));
}

TEST_CASE(graph_bind_in_index_out_of_range) {
    FolderSpec folder;
    folder.coders = {copyCoder(), copyCoder()};
    folder.binds = {{99, 0}};  // totalIn = 2.
    folder.unpackSizes = {10, 10};
    Report report = scanFolder(folder, {10});
    const auto* issue = findIssue(report, IssueCode::BindIndexOutOfRange);
    CHECK(issue != nullptr);
    CHECK(issue->message.find("InIndex 99") != std::string::npos);
}

TEST_CASE(graph_bind_out_index_out_of_range) {
    FolderSpec folder;
    folder.coders = {copyCoder(), copyCoder()};
    folder.binds = {{1, 7}};  // totalOut = 2.
    folder.unpackSizes = {10, 10};
    Report report = scanFolder(folder, {10});
    const auto* issue = findIssue(report, IssueCode::BindIndexOutOfRange);
    CHECK(issue != nullptr);
    CHECK(issue->message.find("OutIndex 7") != std::string::npos);
}

TEST_CASE(graph_packed_index_out_of_range) {
    FolderSpec folder;
    CoderSpec complexCoder;
    complexCoder.id = {0x00};
    complexCoder.complex = true;
    complexCoder.numIn = 3;
    complexCoder.numOut = 1;
    folder.coders = {complexCoder};
    // totalIn=3, totalOut=1 -> 0 binds -> 3 explicit packed indices.
    folder.packed = {0, 1, 9};
    folder.unpackSizes = {5};
    Report report = scanFolder(folder, {1, 1, 1}, Limits{}, 64);
    CHECK(report.hasError(IssueCode::PackedIndexOutOfRange));
}

TEST_CASE(graph_duplicate_packed_index_detected) {
    FolderSpec folder;
    CoderSpec complexCoder;
    complexCoder.id = {0x00};
    complexCoder.complex = true;
    complexCoder.numIn = 3;
    complexCoder.numOut = 1;
    folder.coders = {complexCoder};
    folder.packed = {0, 1, 1};
    folder.unpackSizes = {5};
    Report report = scanFolder(folder, {1, 1, 1}, Limits{}, 64);
    CHECK(report.hasError(IssueCode::DuplicatePackedIndex));
}

TEST_CASE(pack_pos_overflow_detected) {
    const std::vector<uint8_t> pack =
        buildPackInfo(UINT64_MAX - 10, {100});
    BuiltArchive archive = archiveWithSequence({pack}, 64);
    Report report = scanBuilt(archive);
    CHECK(report.hasError(IssueCode::PackPosOverflow));
}

TEST_CASE(pack_interval_out_of_bounds_detected) {
    // PackSize = 4 GiB on a tiny file: PackPos + PackSize cannot fit.
    const std::vector<uint8_t> pack =
        buildPackInfo(0, {0x100000000ULL});
    BuiltArchive archive = archiveWithSequence({pack}, 4);
    Report report = scanBuilt(archive);
    CHECK(report.hasError(IssueCode::PackStreamOutOfBounds));
}

TEST_CASE(pack_sequential_streams_are_contiguous_not_overlapping) {
    const std::vector<uint8_t> pack = buildPackInfo(0, {10, 20, 30});
    BuiltArchive archive = archiveWithSequence({pack}, 60);
    Report report = scanBuilt(archive);
    CHECK_FALSE(report.hasError(IssueCode::PackIntervalsOverlap));
    CHECK_EQ(report.packIntervals.size(), 3u);
    CHECK_EQ(report.packIntervals[0].start, 32u);
    CHECK_EQ(report.packIntervals[0].end, 42u);
    CHECK_EQ(report.packIntervals[1].start, 42u);
    CHECK_EQ(report.packIntervals[1].end, 62u);
    CHECK_EQ(report.packIntervals[2].start, 62u);
    CHECK_EQ(report.packIntervals[2].end, 92u);
}

TEST_CASE(pack_overlapping_intervals_across_packinfos_detected) {
    // Two PackInfo blocks claiming overlapping file ranges.
    const std::vector<uint8_t> packA = buildPackInfo(0, {100});    // [32,132)
    const std::vector<uint8_t> packB = buildPackInfo(40, {100});  // [72,172)
    BuiltArchive archive = archiveWithSequence({packA, packB}, 256);
    Report report = scanBuilt(archive);
    CHECK(report.hasError(IssueCode::PackIntervalsOverlap));
}

TEST_CASE(pack_interval_overlap_with_offset_disjoint_ok) {
    const std::vector<uint8_t> packA = buildPackInfo(0, {100});    // [32,132)
    const std::vector<uint8_t> packB = buildPackInfo(100, {50});  // [132,182)
    BuiltArchive archive = archiveWithSequence({packA, packB}, 256);
    Report report = scanBuilt(archive);
    CHECK_FALSE(report.hasError(IssueCode::PackIntervalsOverlap));
}

TEST_CASE(non_canonical_number_inside_archive_flagged) {
    // Hand-craft a PackInfo whose PackPos uses the non-canonical form
    // 80 00 (decodes to 0, but should be the single byte 00).
    Writer writer;
    writer.u8(0x06);
    writer.out.push_back(0x80);
    writer.out.push_back(0x00);
    writer.number(1);       // NumPackStreams
    writer.u8(0x09);
    writer.number(4);       // PackSize
    writer.u8(0x00);        // PackInfo end
    const std::vector<uint8_t> badPack = writer.take();
    BuiltArchive archive = archiveWithSequence({badPack}, 64);
    Report report = scanBuilt(archive);
    CHECK(report.hasError(IssueCode::NumberNonCanonical));
}
