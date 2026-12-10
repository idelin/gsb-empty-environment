#include "tar_test_util.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

using namespace tarstream;
using namespace tsu;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                               \
    do {                                                                                          \
        ++g_checks;                                                                               \
        if (!(cond)) {                                                                            \
            ++g_failures;                                                                         \
            std::cerr << "CHECK failed " << __FILE__ << ':' << __LINE__ << " -> " #cond << '\n';   \
        }                                                                                         \
    } while (0)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                          \
        ++g_checks;                                                                               \
        auto&& check_a = (a);                                                                     \
        auto&& check_b = (b);                                                                     \
        if (!(check_a == check_b)) {                                                              \
            ++g_failures;                                                                         \
            std::cerr << "CHECK_EQ failed " << __FILE__ << ':' << __LINE__ << " -> " #a " == " #b  \
                      << '\n';                                                                    \
        }                                                                                         \
    } while (0)

struct TestCase {
    const char* name;
    void (*fn)();
};

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*fn)()) { testRegistry().push_back({name, fn}); }
};

#define TEST_CASE(name)                                                                            \
    static void name();                                                                           \
    static TestRegistrar registrar_##name(#name, name);                                            \
    static void name()

std::vector<std::uint8_t> bytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

void recomputeChecksum(std::vector<std::uint8_t>& archive, std::size_t header_offset) {
    std::memset(archive.data() + header_offset + CHECKSUM_OFFSET, ' ', CHECKSUM_LENGTH);
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < BLOCK_SIZE; ++i)
        sum += archive[header_offset + i];
    char field[8];
    std::snprintf(field, sizeof(field), "%06o", static_cast<unsigned>(sum));
    field[7] = ' ';
    std::memcpy(archive.data() + header_offset + CHECKSUM_OFFSET, field, 8);
}

// Absolute offset of a comma-token inside a GNU.sparse.map record embedded in
// a TarWriter-produced PAX entry located at archive offset 0.
std::uint64_t mapTokenAbsolute(const std::string& map_value, std::size_t token_index) {
    std::string pax_payload = TarWriter::paxEncode({{"GNU.sparse.map", map_value}});
    std::string needle = "GNU.sparse.map=";
    std::size_t value_in_payload = pax_payload.find(needle) + needle.size();
    std::uint64_t value_base = BLOCK_SIZE + value_in_payload;  // x header at 0
    std::size_t token = 0;
    std::size_t pos = 0;
    while (token < token_index) {
        pos = map_value.find(',', pos) + 1;
        ++token;
    }
    return value_base + pos;
}

std::vector<std::uint8_t> buildSparseArchive(const std::string& map_value,
                                            std::uint64_t header_size,
                                            const std::string& extra_pax = "",
                                            char target_type = 'S',
                                            const std::string& payload = "") {
    TarWriter writer;
    std::vector<std::pair<std::string, std::string>> records{{"GNU.sparse.map", map_value}};
    if (!extra_pax.empty()) records.emplace_back("GNU.sparse.realsize", extra_pax);
    writer.addPax(records);
    HeaderSpec header;
    header.name = "sparse.dat";
    header.typeflag = static_cast<unsigned>(target_type);
    header.size = header_size;
    writer.addHeader(header);
    writer.addPayload(payload.empty()
                          ? std::string(static_cast<std::size_t>(header_size), 'D')
                          : payload);
    writer.addZeroBlocks(2);
    return writer.take();
}

// ---------------------------------------------------------------------------

TEST_CASE(test_basic_regular_entry) {
    TarWriter writer;
    const std::string content = "Hello, streaming TAR!\n";
    HeaderSpec header;
    header.name = "hello.txt";
    header.typeflag = '0';
    header.mode = 0644;
    header.uid = 1000;
    header.gid = 1000;
    header.size = content.size();
    header.mtime = 1700000000;
    header.uname = "alice";
    header.gname = "staff";
    writer.addHeader(header);
    writer.addPayload(content);
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();

    Trace trace = runTrace(archive, FeedStrategy::Whole);
    CHECK(!trace.failed);
    if (trace.failed) std::cerr << trace.error.to_string() << '\n';
    CHECK_EQ(trace.entries.size(), 1u);
    if (trace.entries.size() == 1) {
        const EntrySnapshot& entry = trace.entries[0];
        CHECK_EQ(entry.name, std::string("hello.txt"));
        CHECK_EQ(entry.typeflag, static_cast<unsigned>('0'));
        CHECK_EQ(entry.mode, 0644u);
        CHECK_EQ(entry.uid, 1000ull);
        CHECK_EQ(entry.gid, 1000ull);
        CHECK_EQ(entry.size, static_cast<std::uint64_t>(content.size()));
        CHECK_EQ(entry.mtime, 1700000000ull);
        CHECK_EQ(entry.uname, std::string("alice"));
        CHECK_EQ(entry.gname, std::string("staff"));
        CHECK(entry.reconstructed == bytes(content));
        CHECK_EQ(entry.slices.size(), 1u);
        CHECK_EQ(entry.slices[0].logical_offset, 0ull);
    }
    CHECK(trace.end_seen);
    assertChunkInvariant(archive, "basic-regular");
}

TEST_CASE(test_directory_symlink_hardlink) {
    TarWriter writer;
    HeaderSpec dir;
    dir.name = "adir/";
    dir.typeflag = '5';
    dir.mode = 0755;
    writer.addHeader(dir);
    writer.addZeroBlocks(0);  // size 0 -> no payload

    HeaderSpec link;
    link.name = "link";
    link.typeflag = '2';
    link.linkname = "target/file";
    link.mode = 0777;
    writer.addHeader(link);

    HeaderSpec hard;
    hard.name = "hard";
    hard.typeflag = '1';
    hard.linkname = "adir/";
    writer.addHeader(hard);
    writer.addZeroBlocks(2);

    std::vector<std::uint8_t> archive = writer.take();
    Trace trace = runTrace(archive, FeedStrategy::Byte);
    CHECK(!trace.failed);
    if (trace.failed) std::cerr << trace.error.to_string() << '\n';
    CHECK_EQ(trace.entries.size(), 3u);
    if (trace.entries.size() == 3) {
        CHECK_EQ(trace.entries[0].typeflag, static_cast<unsigned>('5'));
        CHECK_EQ(trace.entries[0].name, std::string("adir/"));
        CHECK_EQ(trace.entries[1].typeflag, static_cast<unsigned>('2'));
        CHECK_EQ(trace.entries[1].linkname, std::string("target/file"));
        CHECK_EQ(trace.entries[2].typeflag, static_cast<unsigned>('1'));
        CHECK_EQ(trace.entries[2].linkname, std::string("adir/"));
    }
    assertChunkInvariant(archive, "dir-link-hard");
}

TEST_CASE(test_dual_checksum_and_mismatch_offsets) {
    // High-byte name (UTF-8) with a checksum computed using signed char sums.
    TarWriter signed_writer;
    const std::string utf8_name = "caf\xc3\xa9-\xe2\x98\x83.txt";
    const std::string content = "signed-checksum";
    HeaderSpec signed_header;
    signed_header.name = utf8_name;
    signed_header.size = content.size();
    signed_header.signed_checksum = true;
    signed_writer.addHeader(signed_header);
    signed_writer.addPayload(content);
    signed_writer.addZeroBlocks(2);
    std::vector<std::uint8_t> signed_archive = signed_writer.take();
    Trace signed_trace = runTrace(signed_archive, FeedStrategy::Byte);
    CHECK(!signed_trace.failed);
    if (signed_trace.failed) std::cerr << signed_trace.error.to_string() << '\n';
    if (!signed_trace.entries.empty())
        CHECK_EQ(signed_trace.entries[0].name, utf8_name);
    assertChunkInvariant(signed_archive, "signed-checksum");

    // Corrupt checksum on the very first header.
    TarWriter bad_writer;
    HeaderSpec bad_header;
    bad_header.name = "bad.txt";
    bad_header.size = 4;
    bad_header.corrupt_checksum = true;
    bad_writer.addHeader(bad_header);
    bad_writer.addPayload("data");
    bad_writer.addZeroBlocks(2);
    std::vector<std::uint8_t> bad_archive = bad_writer.take();
    Trace bad_trace = runTrace(bad_archive, FeedStrategy::Whole);
    CHECK(bad_trace.failed);
    CHECK_EQ(bad_trace.error.kind, ErrorKind::InvalidChecksum);
    CHECK_EQ(bad_trace.error.offset, 0ull);
    assertChunkInvariant(bad_archive, "bad-checksum-first");

    // Corrupt checksum on the second header (after one 512-byte payload block).
    TarWriter two_writer;
    HeaderSpec first;
    first.name = "first.txt";
    first.size = 3;
    two_writer.addHeader(first);
    two_writer.addPayload("abc");  // pads to a full block
    HeaderSpec second;
    second.name = "second.txt";
    second.size = 4;
    second.corrupt_checksum = true;
    two_writer.addHeader(second);
    two_writer.addPayload("data");
    two_writer.addZeroBlocks(2);
    std::vector<std::uint8_t> two_archive = two_writer.take();
    Trace two_trace = runTrace(two_archive, FeedStrategy::Random, 42);
    CHECK(two_trace.failed);
    CHECK_EQ(two_trace.error.kind, ErrorKind::InvalidChecksum);
    CHECK_EQ(two_trace.error.offset, 1024ull);
    assertChunkInvariant(two_archive, "bad-checksum-second");
}

TEST_CASE(test_checksum_field_formats) {
    TarWriter writer;
    HeaderSpec header;
    header.name = "fmt.txt";
    header.size = 1;
    writer.addHeader(header);
    writer.addPayload("x");
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();

    // Read the canonical stored checksum value.
    std::uint64_t canonical = 0;
    for (std::size_t i = CHECKSUM_OFFSET; i < CHECKSUM_OFFSET + 6; ++i)
        canonical = canonical * 8 + static_cast<std::uint64_t>(archive[i] - '0');

    // 7 octal digits + NUL terminator.
    std::memset(archive.data() + CHECKSUM_OFFSET, 0, CHECKSUM_LENGTH);
    std::snprintf(reinterpret_cast<char*>(archive.data() + CHECKSUM_OFFSET), CHECKSUM_LENGTH,
                  "%07o", static_cast<unsigned>(canonical));
    Trace seven = runTrace(archive, FeedStrategy::Whole);
    CHECK(!seven.failed);
    if (seven.failed) std::cerr << seven.error.to_string() << '\n';

    // Space-padded six digits with trailing space (no NUL in field).
    recomputeChecksum(archive, 0);  // restore canonical first
    char field[8]{};
    std::snprintf(field, sizeof(field), " %06o", static_cast<unsigned>(canonical));
    std::memcpy(archive.data() + CHECKSUM_OFFSET, field, 8);
    Trace spaced = runTrace(archive, FeedStrategy::Byte);
    CHECK(!spaced.failed);
    if (spaced.failed) std::cerr << spaced.error.to_string() << '\n';
}

TEST_CASE(test_base256_encoding) {
    // Large size declared via Base-256: metadata is visible at on_entry but the
    // finite stream is truncated while delivering the declared payload.
    const std::uint64_t huge_size = (1ULL << 40) + 123;
    TarWriter writer;
    HeaderSpec header;
    header.name = "huge.bin";
    header.typeflag = '0';
    header.size = huge_size;
    header.base256_size = true;
    writer.addHeader(header);
    writer.addPayload("small");
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();
    Trace trace = runTrace(archive, FeedStrategy::Whole);
    CHECK_EQ(trace.entries.size(), 1u);
    if (!trace.entries.empty()) CHECK_EQ(trace.entries[0].size, huge_size);
    CHECK(trace.failed);
    CHECK_EQ(trace.error.kind, ErrorKind::Truncated);
    CHECK_EQ(trace.error.offset, static_cast<std::uint64_t>(archive.size()));
    assertChunkInvariant(archive, "base256-huge-size");

    // Base-256 uid beyond 32 bits in an otherwise complete archive: patch the
    // 8-byte uid field with the Base-256 encoding and repair the checksum.
    TarWriter uid_writer;
    HeaderSpec uid_header;
    uid_header.name = "uid.bin";
    uid_header.size = 2;
    uid_writer.addHeader(uid_header);
    uid_writer.addPayload("ab");
    uid_writer.addZeroBlocks(2);
    std::vector<std::uint8_t> uid_archive = uid_writer.take();
    std::vector<std::uint8_t> uid_field = encodeBase256(0x100000000ULL + 7, 8);
    std::memcpy(uid_archive.data() + 108, uid_field.data(), 8);
    recomputeChecksum(uid_archive, 0);
    Trace uid_trace = runTrace(uid_archive, FeedStrategy::Byte);
    CHECK(!uid_trace.failed);
    if (uid_trace.failed) std::cerr << uid_trace.error.to_string() << '\n';
    if (!uid_trace.entries.empty())
        CHECK_EQ(uid_trace.entries[0].uid, 0x100000007ULL);
    assertChunkInvariant(uid_archive, "base256-uid");
}

TEST_CASE(test_base256_overflow_rejected) {
    TarWriter writer;
    HeaderSpec header;
    header.name = "overflow.bin";
    header.size = 0;
    writer.addHeader(header);
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();
    // Replace the 12-byte size field with a 95-bit Base-256 value.
    std::uint8_t encoded[12];
    encoded[0] = 0x80;
    for (int i = 1; i < 12; ++i) encoded[i] = 0xFF;
    std::memcpy(archive.data() + 124, encoded, sizeof(encoded));
    recomputeChecksum(archive, 0);
    Trace trace = runTrace(archive, FeedStrategy::Whole);
    CHECK(trace.failed);
    CHECK(trace.error.kind == ErrorKind::IntegerOverflow ||
          trace.error.kind == ErrorKind::InvalidOctal);
    CHECK_EQ(trace.error.offset, 0ull);
    assertChunkInvariant(archive, "base256-overflow");
}

TEST_CASE(test_pax_global_local_lifecycle_and_overrides) {
    TarWriter writer;
    writer.addPax({{"uname", "global-user"},
                  {"gname", "global-group"},
                  {"comment", "global-attr"}},
                 /*global=*/true);

    const std::string long_path = "pax/" + std::string(120, 'x') + ".txt";
    const std::string content_a = "PAX-PATH-CONTENT";  // 16 bytes
    writer.addPax({{"path", long_path},
                   {"size", std::to_string(content_a.size())},
                   {"mtime", "1700000000.250"}});
    HeaderSpec a;
    a.name = "short-a";  // overridden by PAX path
    a.size = 0;          // overridden by PAX size (drives framing)
    a.uname = "header-user";
    writer.addHeader(a);
    writer.addPayload(content_a);

    HeaderSpec b;
    b.name = "b.txt";
    b.size = 3;
    writer.addHeader(b);
    writer.addPayload("BBB");

    writer.addPax({{"path", "c/override"}, {"uname", "local-user"}});
    HeaderSpec c;
    c.name = "c-header";
    c.size = 1;
    writer.addHeader(c);
    writer.addPayload("C");

    HeaderSpec d;
    d.name = "d.txt";
    d.size = 1;
    writer.addHeader(d);
    writer.addPayload("D");
    writer.addZeroBlocks(2);

    std::vector<std::uint8_t> archive = writer.take();
    Trace trace = runTrace(archive, FeedStrategy::Whole);
    CHECK(!trace.failed);
    if (trace.failed) std::cerr << trace.error.to_string() << '\n';
    CHECK_EQ(trace.entries.size(), 4u);
    if (trace.entries.size() == 4) {
        CHECK_EQ(trace.entries[0].name, long_path);
        CHECK_EQ(trace.entries[0].size, static_cast<std::uint64_t>(content_a.size()));
        CHECK_EQ(trace.entries[0].mtime, 1700000000ull);
        CHECK_EQ(trace.entries[0].uname, std::string("global-user"));  // global beats header
        CHECK_EQ(trace.entries[0].gname, std::string("global-group"));
        CHECK(trace.entries[0].pax_applied);
        CHECK_EQ(trace.entries[0].global_pax.size(), 3u);
        CHECK_EQ(trace.entries[0].local_pax.size(), 3u);
        CHECK_EQ(trace.entries[0].global_pax[0].record_offset, BLOCK_SIZE);
        CHECK(trace.entries[0].reconstructed == bytes(content_a));

        CHECK_EQ(trace.entries[1].name, std::string("b.txt"));
        CHECK_EQ(trace.entries[1].uname, std::string("global-user"));
        CHECK_EQ(trace.entries[1].local_pax.size(), 0u);  // local table consumed
        CHECK_EQ(trace.entries[1].global_pax.size(), 3u);
        CHECK(trace.entries[1].reconstructed == bytes("BBB"));

        CHECK_EQ(trace.entries[2].name, std::string("c/override"));
        CHECK_EQ(trace.entries[2].uname, std::string("local-user"));  // local overrides global
        CHECK_EQ(trace.entries[2].local_pax.size(), 2u);
        CHECK(trace.entries[2].reconstructed == bytes("C"));

        CHECK_EQ(trace.entries[3].name, std::string("d.txt"));
        CHECK_EQ(trace.entries[3].uname, std::string("global-user"));  // local cleared
        CHECK_EQ(trace.entries[3].local_pax.size(), 0u);
        CHECK(trace.entries[3].reconstructed == bytes("D"));
    }
    assertChunkInvariant(archive, "pax-lifecycle");
}

TEST_CASE(test_pax_syntax_errors) {
    struct Case {
        std::string payload;
        std::uint64_t expected_offset;
        ErrorKind expected_kind;
        const char* label;
    };
    const std::uint64_t pax_data_base = BLOCK_SIZE;  // single x header at offset 0
    std::vector<Case> cases = {
        {"bad length here\n", pax_data_base, ErrorKind::PaxSyntax, "no-digits"},
        {"3X k=v\n", pax_data_base + 1, ErrorKind::PaxSyntax, "bad-space"},
        {"9 abcdef\n", pax_data_base + 2, ErrorKind::PaxSyntax, "missing-equals"},
        {"99 k=v\n", pax_data_base, ErrorKind::PaxSyntax, "length-overrun"},
        {"999999999999999999999999999999 k=v\n", pax_data_base, ErrorKind::PaxSyntax,
         "length-overflow"},
    };
    for (const Case& test_case : cases) {
        TarWriter writer;
        writer.addPaxRaw(test_case.payload);
        writer.addZeroBlocks(2);
        std::vector<std::uint8_t> archive = writer.take();
        Trace trace = runTrace(archive, FeedStrategy::Whole);
        CHECK(trace.failed);
        CHECK_EQ(static_cast<int>(trace.error.kind), static_cast<int>(test_case.expected_kind));
        CHECK_EQ(trace.error.offset, test_case.expected_offset);
        if (trace.error.kind != test_case.expected_kind ||
            trace.error.offset != test_case.expected_offset) {
            std::cerr << "PAX case " << test_case.label << " got "
                      << trace.error.to_string() << " expected offset "
                      << test_case.expected_offset << '\n';
        }
        assertChunkInvariant(archive, std::string("pax-syntax-") + test_case.label);
    }

    // Valid first record followed by a malformed second record.
    std::string first = TarWriter::paxRecord("a", "1");  // "6 a=1\n"
    TarWriter writer;
    writer.addPaxRaw(first + "garbage\n");
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();
    Trace trace = runTrace(archive, FeedStrategy::Random, 7);
    CHECK(trace.failed);
    CHECK_EQ(trace.error.kind, ErrorKind::PaxSyntax);
    CHECK_EQ(trace.error.offset, pax_data_base + first.size());
    assertChunkInvariant(archive, "pax-second-record");
}

TEST_CASE(test_pax_error_offset_after_preceding_entry) {
    TarWriter writer;
    HeaderSpec first;
    first.name = "a.txt";
    first.size = 3;
    writer.addHeader(first);  // header at 0..511
    writer.addPayload("abc");  // payload block at 512..1023

    writer.addPaxRaw("bad record\n");  // x header at 1024; PAX data starts at 1536
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();

    Trace trace = runTrace(archive, FeedStrategy::Byte);
    CHECK(trace.failed);
    CHECK_EQ(trace.error.kind, ErrorKind::PaxSyntax);
    CHECK_EQ(trace.error.offset, 1536ull);
    assertChunkInvariant(archive, "pax-late-offset");
}

TEST_CASE(test_sparse_map_valid_and_reconstruction) {
    const std::string sparse_payload = std::string(10, 'A') + std::string(20, 'B');
    std::vector<std::uint8_t> archive =
        buildSparseArchive("0,10,1024,20", 30, "", 'S', sparse_payload);
    Trace trace = runTrace(archive, FeedStrategy::Whole);
    CHECK(!trace.failed);
    if (trace.failed) std::cerr << trace.error.to_string() << '\n';
    CHECK_EQ(trace.entries.size(), 1u);
    if (!trace.entries.empty()) {
        const EntrySnapshot& entry = trace.entries[0];
        CHECK(entry.sparse);
        CHECK_EQ(entry.extents.size(), 2u);
        if (entry.extents.size() == 2) {
            CHECK_EQ(entry.extents[0].offset, 0ull);
            CHECK_EQ(entry.extents[0].size, 10ull);
            CHECK_EQ(entry.extents[1].offset, 1024ull);
            CHECK_EQ(entry.extents[1].size, 20ull);
        }
        CHECK_EQ(entry.logical_size, 1044ull);
        std::vector<std::uint8_t> expected(1044, 0);
        std::memset(expected.data(), 'A', 10);
        std::memset(expected.data() + 1024, 'B', 20);
        CHECK(entry.reconstructed == expected);
        CHECK_EQ(entry.slices.size(), 2u);
        CHECK_EQ(entry.slices[0].logical_offset, 0ull);
        CHECK_EQ(entry.slices[0].bytes.size(), 10u);
        CHECK_EQ(entry.slices[1].logical_offset, 1024ull);
        CHECK_EQ(entry.slices[1].bytes.size(), 20u);
    }
    assertChunkInvariant(archive, "sparse-valid");

    std::vector<std::uint8_t> real_size = buildSparseArchive("0,10,1024,20", 30, "2048");
    Trace real_trace = runTrace(real_size, FeedStrategy::Byte);
    CHECK(!real_trace.failed);
    if (real_trace.failed) std::cerr << real_trace.error.to_string() << '\n';
    if (!real_trace.entries.empty())
        CHECK_EQ(real_trace.entries[0].logical_size, 2048ull);
    assertChunkInvariant(real_size, "sparse-realsize");

    // A zero-length extent in the map is a no-op and must not break delivery.
    const std::string zero_extent_payload = std::string(10, 'A') + std::string(20, 'B');
    std::vector<std::uint8_t> zero_extent =
        buildSparseArchive("0,10,100,0,1024,20", 30, "", 'S', zero_extent_payload);
    Trace zero_trace = runTrace(zero_extent, FeedStrategy::Random, 17);
    CHECK(!zero_trace.failed);
    if (zero_trace.failed) std::cerr << zero_trace.error.to_string() << '\n';
    if (!zero_trace.entries.empty()) {
        CHECK_EQ(zero_trace.entries[0].extents.size(), 3u);
        std::vector<std::uint8_t> zero_expected(1044, 0);
        std::memset(zero_expected.data(), 'A', 10);
        std::memset(zero_expected.data() + 1024, 'B', 20);
        CHECK(zero_trace.entries[0].reconstructed == zero_expected);
    }
    assertChunkInvariant(zero_extent, "sparse-zero-extent");
}

TEST_CASE(test_sparse_map_errors) {
    struct Case {
        std::string map;
        std::uint64_t header_size;
        std::string realsize;
        ErrorKind kind;
        std::size_t token_index;  // token whose start is the expected offset
        const char* label;
    };
    std::vector<Case> cases = {
        {"0,100,50,10", 110, "", ErrorKind::SparseOverlap, 2, "overlap-adjacent"},
        {"0,10,0,20", 30, "", ErrorKind::SparseOverlap, 2, "same-offset"},
        {"-1,10", 10, "", ErrorKind::SparseMap, 0, "negative-offset"},
        {"0,1,2", 3, "", ErrorKind::SparseMap, 2, "odd-token-count"},
        {"18446744073709551615,1", 2, "", ErrorKind::SparseRange, 0, "uint64-overflow"},
        {"0,100", 100, "50", ErrorKind::SparseRange, 0, "beyond-realsize"},
        {"0,100", 10, "", ErrorKind::SparseRange, 0, "chunks-exceed-size"},
    };
    for (const Case& test_case : cases) {
        std::vector<std::uint8_t> archive =
            buildSparseArchive(test_case.map, test_case.header_size, test_case.realsize);
        Trace trace = runTrace(archive, FeedStrategy::Whole);
        CHECK(trace.failed);
        CHECK_EQ(static_cast<int>(trace.error.kind), static_cast<int>(test_case.kind));
        std::uint64_t expected_offset = mapTokenAbsolute(test_case.map, test_case.token_index);
        CHECK_EQ(trace.error.offset, expected_offset);
        if (trace.error.kind != test_case.kind || trace.error.offset != expected_offset) {
            std::cerr << "sparse case " << test_case.label << " got "
                      << trace.error.to_string() << " expected offset " << expected_offset << '\n';
        }
        assertChunkInvariant(archive, std::string("sparse-error-") + test_case.label);
    }
}

TEST_CASE(test_pax_zero_vs_eof_truncation) {
    TarWriter writer;
    const std::string content(4096, 'Z');
    HeaderSpec header;
    header.name = "big.bin";
    header.size = content.size();
    writer.addHeader(header);
    writer.addPayload(content);
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> full = writer.take();
    CHECK_EQ(full.size() % BLOCK_SIZE, 0u);

    // Remove the second zero block: exactly one zero block remains.
    std::vector<std::uint8_t> one_zero(full.begin(), full.end() - BLOCK_SIZE);
    Trace one_trace = runTrace(one_zero, FeedStrategy::Whole);
    CHECK(one_trace.failed);
    CHECK_EQ(one_trace.error.kind, ErrorKind::Truncated);
    CHECK_EQ(one_trace.error.offset, static_cast<std::uint64_t>(one_zero.size()));
    assertChunkInvariant(one_zero, "single-zero-block");

    // Cut 300 bytes into the first zero block (incomplete header assembly).
    std::vector<std::uint8_t> mid_zero(full.begin(),
                                       full.end() - 2 * BLOCK_SIZE + 300);
    Trace mid_trace = runTrace(mid_zero, FeedStrategy::Byte);
    CHECK(mid_trace.failed);
    CHECK_EQ(mid_trace.error.kind, ErrorKind::Truncated);
    CHECK_EQ(mid_trace.error.offset,
             static_cast<std::uint64_t>(full.size() - 2 * BLOCK_SIZE));
    assertChunkInvariant(mid_zero, "mid-zero-block");

    // Cut 100 bytes into the entry payload.
    std::vector<std::uint8_t> mid_payload(full.begin(), full.begin() + BLOCK_SIZE + 100);
    Trace payload_trace = runTrace(mid_payload, FeedStrategy::Random, 11);
    CHECK(payload_trace.failed);
    CHECK_EQ(payload_trace.error.kind, ErrorKind::Truncated);
    CHECK_EQ(payload_trace.error.offset, BLOCK_SIZE + 100ull);
    assertChunkInvariant(mid_payload, "mid-payload");

    // No EOF zero blocks at all, clean block boundary after padding.
    TarWriter no_eof_writer;
    HeaderSpec small;
    small.name = "small.txt";
    small.size = 10;
    no_eof_writer.addHeader(small);
    no_eof_writer.addPayload("0123456789");
    std::vector<std::uint8_t> no_eof = no_eof_writer.take();
    Trace no_eof_trace = runTrace(no_eof, FeedStrategy::Block512);
    CHECK(no_eof_trace.failed);
    CHECK_EQ(no_eof_trace.error.kind, ErrorKind::Truncated);
    CHECK_EQ(no_eof_trace.error.offset, static_cast<std::uint64_t>(no_eof.size()));
    assertChunkInvariant(no_eof, "no-eof-blocks");
}

TEST_CASE(test_security_policy_and_faithful_links) {
    // Empty stream: immediate truncation at offset 0, stable across chunkings.
    {
        std::vector<std::uint8_t> empty;
        Trace trace = runTrace(empty, FeedStrategy::Whole);
        CHECK(trace.failed);
        CHECK_EQ(trace.error.kind, ErrorKind::Truncated);
        CHECK_EQ(trace.error.offset, 0ull);
        assertChunkInvariant(empty, "empty-stream");
    }

    // Two zero blocks alone form a valid empty archive.
    {
        TarWriter writer;
        writer.addZeroBlocks(2);
        std::vector<std::uint8_t> archive = writer.take();
        Trace trace = runTrace(archive, FeedStrategy::Byte);
        CHECK(!trace.failed);
        if (trace.failed) std::cerr << trace.error.to_string() << '\n';
        CHECK(trace.end_seen);
        CHECK_EQ(trace.entries.size(), 0u);
        assertChunkInvariant(archive, "eof-only");
    }

    // Trailing bytes after the two EOF zero blocks are ignored by the streaming
    // parser (the archive boundary was already reached).
    {
        TarWriter writer;
        HeaderSpec header;
        header.name = "x.txt";
        header.size = 1;
        writer.addHeader(header);
        writer.addPayload("z");
        writer.addZeroBlocks(2);
        std::vector<std::uint8_t> archive = writer.take();
        archive.insert(archive.end(), {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11});
        Trace trace = runTrace(archive, FeedStrategy::Random, 23);
        CHECK(!trace.failed);
        if (trace.failed) std::cerr << trace.error.to_string() << '\n';
        CHECK(trace.end_seen);
        CHECK_EQ(trace.entries.size(), 1u);
        CHECK(trace.entries[0].reconstructed == bytes("z"));
        assertChunkInvariant(archive, "trailing-after-eof");
    }

    TarWriter writer;
    HeaderSpec evil;
    evil.name = "evil/link";
    evil.typeflag = '2';
    evil.linkname = "../../../../../etc/passwd";
    writer.addHeader(evil);
    HeaderSpec absolute_name;
    absolute_name.name = "/etc/hosts";
    absolute_name.typeflag = '0';
    writer.addHeader(absolute_name);
    HeaderSpec parent_name;
    parent_name.name = "../escape.txt";
    parent_name.typeflag = '0';
    writer.addHeader(parent_name);
    HeaderSpec symlink;
    symlink.name = "plain-link";
    symlink.typeflag = '2';
    symlink.linkname = "relative/target";
    writer.addHeader(symlink);
    writer.addZeroBlocks(2);
    std::vector<std::uint8_t> archive = writer.take();

    // Default parser is faithful: everything parses, safety flags are exact.
    Trace faithful = runTrace(archive, FeedStrategy::Whole);
    CHECK(!faithful.failed);
    if (faithful.failed) std::cerr << faithful.error.to_string() << '\n';
    CHECK_EQ(faithful.entries.size(), 4u);
    if (faithful.entries.size() == 4) {
        CHECK(faithful.entries[0].safety.link_has_parent);
        CHECK(faithful.entries[0].safety.link_escapes_root);
        CHECK_EQ(faithful.entries[0].linkname, std::string("../../../../../etc/passwd"));
        CHECK(faithful.entries[1].safety.name_absolute);
        CHECK(faithful.entries[2].safety.name_has_parent);
        CHECK(!faithful.entries[3].safety.link_escapes_root);
    }
    assertChunkInvariant(archive, "security-faithful");

    auto run_strict = [&](SecurityPolicy policy, FeedStrategy strategy, std::uint64_t seed) {
        Options options;
        options.security = policy;
        return runTrace(archive, strategy, seed, options);
    };

    SecurityPolicy escape_policy;
    escape_policy.reject_escaping_link = true;
    Trace strict_escape = run_strict(escape_policy, FeedStrategy::Byte, 0);
    CHECK(strict_escape.failed);
    CHECK_EQ(strict_escape.error.kind, ErrorKind::UnsafePath);
    CHECK_EQ(strict_escape.error.offset, 0ull);  // first entry header

    SecurityPolicy absolute_policy;
    absolute_policy.reject_absolute_name = true;
    Trace strict_abs = run_strict(absolute_policy, FeedStrategy::Whole, 0);
    CHECK(strict_abs.failed);
    CHECK_EQ(strict_abs.error.kind, ErrorKind::UnsafePath);
    CHECK_EQ(strict_abs.error.offset, 512ull);  // entry 1 is '/etc/hosts'

    SecurityPolicy parent_policy;
    parent_policy.reject_parent_name = true;
    Trace strict_parent = run_strict(parent_policy, FeedStrategy::Random, 5);
    CHECK(strict_parent.failed);
    CHECK_EQ(strict_parent.error.kind, ErrorKind::UnsafePath);
    // First entry 'evil/link' has no parent component in its NAME; the link
    // parent check is a separate policy, so name policy reaches entry 3 at
    // offset 2*512.
    CHECK_EQ(strict_parent.error.offset, 1024ull);

    SecurityPolicy symlink_policy;
    symlink_policy.reject_symlink = true;
    Trace strict_sym = run_strict(symlink_policy, FeedStrategy::Block512, 0);
    CHECK(strict_sym.failed);
    CHECK_EQ(strict_sym.error.kind, ErrorKind::UnsafePath);
    CHECK_EQ(strict_sym.error.offset, 0ull);

    // Strict policy results must also be chunk-invariant.
    Trace baseline = run_strict(escape_policy, FeedStrategy::Whole, 0);
    for (FeedStrategy strategy : {FeedStrategy::Byte, FeedStrategy::Fixed7,
                                  FeedStrategy::Random, FeedStrategy::Block512}) {
        Trace candidate = run_strict(escape_policy, strategy, 99);
        std::vector<std::string> diffs = diffTraces(baseline, candidate);
        CHECK(diffs.empty());
        for (const std::string& diff : diffs) std::cerr << diff << '\n';
    }
}

TEST_CASE(test_gnu_long_names) {
    const std::string long_name = "gnu/" + std::string(180, 'z') + "/file-name.txt";
    TarWriter writer;
    writer.addGnuLong(long_name, 'L');
    HeaderSpec header;
    header.name = "short";
    header.size = 5;
    writer.addHeader(header);
    writer.addPayload("hello");

    const std::string long_link = std::string(160, 'l');
    writer.addGnuLong(long_link, 'K');
    HeaderSpec link_header;
    link_header.name = "link-short";
    link_header.typeflag = '2';
    writer.addHeader(link_header);
    writer.addZeroBlocks(2);

    std::vector<std::uint8_t> archive = writer.take();
    Trace trace = runTrace(archive, FeedStrategy::Random, 3);
    CHECK(!trace.failed);
    if (trace.failed) std::cerr << trace.error.to_string() << '\n';
    CHECK_EQ(trace.entries.size(), 2u);
    if (trace.entries.size() == 2) {
        CHECK(trace.entries[0].gnu_long_name);
        CHECK_EQ(trace.entries[0].name, long_name);
        CHECK(trace.entries[0].reconstructed == bytes("hello"));
        CHECK(trace.entries[1].gnu_long_link);
        CHECK_EQ(trace.entries[1].linkname, long_link);
    }
    assertChunkInvariant(archive, "gnu-long");
}

std::vector<std::uint8_t> randomContent(std::mt19937& rng, std::size_t max_length) {
    std::size_t length = rng() % (max_length + 1);
    std::vector<std::uint8_t> content(length);
    for (std::size_t i = 0; i < length; ++i) content[i] = static_cast<std::uint8_t>(rng() & 0xFF);
    return content;
}

TEST_CASE(test_randomized_differential_fuzz) {
    std::mt19937 rng(0x5EED1234u);
    const std::vector<std::string> names = {
        "a", "b.txt", "dir/", "plain/name.bin",
        "caf\xc3\xa9-\xe2\x98\x83", "name with spaces", "trailing.dot.",
        std::string(90, 'n'), "level1/level2/level3/file.dat"};
    const std::vector<std::string> links = {"target", "../up", "../../../etc/x",
                                            "/absolute/target", "a/b/c"};

    for (int iteration = 0; iteration < 240; ++iteration) {
        TarWriter writer;
        if (rng() % 2 == 0) {
            writer.addPax({{"uname", "global-" + std::to_string(rng() % 5)},
                           {"gname", "staff"}},
                          true);
        }
        int entry_count = 1 + rng() % 5;
        for (int entry = 0; entry < entry_count; ++entry) {
            int kind = rng() % 10;
            const std::string& name = names[rng() % names.size()];

            if (kind < 5) {
                // Regular file, possibly with a local PAX path/size override.
                std::vector<std::uint8_t> content = randomContent(rng, iteration < 40 ? 20000 : 4000);
                bool pax_override = (rng() % 3 == 0);
                if (pax_override) {
                    std::string override_path =
                        "ovr/" + std::string(40 + rng() % 120, static_cast<char>('a' + rng() % 26)) +
                        ".dat";
                    writer.addPax({{"path", override_path},
                                   {"size", std::to_string(content.size())},
                                   {"mtime", "1700000000.1"}});
                    HeaderSpec header;
                    header.name = "placeholder";
                    header.size = 0;
                    header.mode = 0600 + (rng() % 0100);
                    writer.addHeader(header);
                    writer.addPayload(std::string(content.begin(), content.end()));
                } else {
                    HeaderSpec header;
                    header.name = name;
                    header.size = content.size();
                    header.mode = 0644;
                    header.uid = rng() % 100000;
                    header.gid = rng() % 100;
                    writer.addHeader(header);
                    writer.addPayload(std::string(content.begin(), content.end()));
                }
            } else if (kind < 7) {
                HeaderSpec dir;
                dir.name = name.empty() ? "dir/" : name;
                dir.typeflag = '5';
                dir.mode = 0755;
                writer.addHeader(dir);
            } else if (kind == 7) {
                HeaderSpec sym;
                sym.name = name;
                sym.typeflag = '2';
                sym.linkname = links[rng() % links.size()];
                writer.addHeader(sym);
            } else if (kind == 8) {
                HeaderSpec hard;
                hard.name = name;
                hard.typeflag = '1';
                hard.linkname = names[rng() % names.size()];
                writer.addHeader(hard);
            } else {
                // Valid non-overlapping GNU.sparse.map entry.
                std::vector<std::pair<std::string, std::string>> records;
                std::string map;
                std::string chunks;
                std::uint64_t cursor = 0;
                int extent_count = 1 + rng() % 5;
                for (int e = 0; e < extent_count; ++e) {
                    std::uint64_t offset = cursor + rng() % 64;
                    std::uint64_t size = 1 + rng() % 128;
                    if (!map.empty()) map += ",";
                    map += std::to_string(offset) + "," + std::to_string(size);
                    chunks.append(static_cast<std::size_t>(size),
                                  static_cast<char>('A' + e % 26));
                    cursor = offset + size;
                }
                records.emplace_back("GNU.sparse.map", map);
                if (rng() % 2) records.emplace_back("GNU.sparse.realsize", std::to_string(cursor));
                writer.addPax(records);
                HeaderSpec sparse_header;
                sparse_header.name = "sparse-" + std::to_string(entry) + ".dat";
                sparse_header.typeflag = 'S';
                sparse_header.size = chunks.size();
                writer.addHeader(sparse_header);
                writer.addPayload(chunks);
            }
        }
        writer.addZeroBlocks(2);
        std::vector<std::uint8_t> archive = writer.take();
        assertChunkInvariant(archive, "random-fuzz-iteration-" + std::to_string(iteration));
    }
}

TEST_CASE(test_mutated_archives_are_chunk_stable) {
    std::mt19937 rng(0xBADF00Du);
    for (int iteration = 0; iteration < 120; ++iteration) {
        const std::string content(200 + rng() % 3000, 'Q');
        TarWriter clean;
        HeaderSpec first;
        first.name = "a.txt";
        first.size = content.size();
        clean.addHeader(first);
        clean.addPayload(content);
        clean.addZeroBlocks(2);
        std::vector<std::uint8_t> archive = clean.take();

        int mutations = 1 + rng() % 3;
        for (int m = 0; m < mutations; ++m) {
            std::size_t position = rng() % archive.size();
            archive[position] = static_cast<std::uint8_t>(rng() & 0xFF);
        }
        assertChunkInvariant(archive, "mutation-" + std::to_string(iteration));
    }
}

}  // namespace

int main() {
    std::cout << "tar_stream test suite: " << testRegistry().size() << " cases\n";
    for (const TestCase& test_case : testRegistry()) {
        std::cout << "[ RUN  ] " << test_case.name << '\n';
        try {
            test_case.fn();
        } catch (const std::exception& ex) {
            ++g_failures;
            std::cerr << "FATAL in " << test_case.name << ": " << ex.what() << '\n';
        }
        std::cout << "[ DONE ] " << test_case.name
                  << (g_failures == 0 ? " ok" : " (failures so far: " +
                                             std::to_string(g_failures) + ")")
                  << '\n';
    }
    std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
    return g_failures == 0 ? 0 : 1;
}
