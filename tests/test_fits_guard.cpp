// Unit tests for fits_guard. No external test framework: a tiny registrar
// harness keeps the deliverable pure C++17 standard library.

#include "fits_guard/fits_guard.hpp"
#include "fits_builder.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace fitsguard;
using namespace fits_test;

namespace {

int g_checks = 0;
int g_failures = 0;

bool hasCode(const Report& report, ErrorCode code) {
    return report.findError(code) != nullptr;
}

} // namespace

namespace testfw {

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase>& cases() {
    static std::vector<TestCase> registry;
    return registry;
}

struct Registrar {
    Registrar(const char* name, void (*function)()) {
        cases().push_back({name, function});
    }
};

} // namespace testfw

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                     \
            ++g_failures;                                                                        \
            std::cerr << "  CHECK failed " << __FILE__ << ":" << __LINE__ << " : " #condition    \
                      << "\n";                                                                   \
        }                                                                                        \
    } while (0)

#define REQUIRE(condition)                                                                       \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                     \
            ++g_failures;                                                                        \
            std::cerr << "  REQUIRE failed " << __FILE__ << ":" << __LINE__ << " : " #condition  \
                      << "\n";                                                                   \
            return;                                                                              \
        }                                                                                        \
    } while (0)

#define TEST_CASE(name)                                                                          \
    static void name();                                                                          \
    static testfw::Registrar g_registrar_##name(#name, name);                                   \
    static void name()

// ---------------------------------------------------------------------------
// Legal samples
// ---------------------------------------------------------------------------

TEST_CASE(valid_primary_image) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 16));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 4));
    builder.appendCard(intCard("NAXIS2", 3));
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>(24, 0xAB));

    Report report = validate(builder.bytes());
    REQUIRE(report.ok());
    REQUIRE(report.hdus.size() == 1);

    const HduInfo& hdu = report.hdus[0];
    CHECK(hdu.kind == "PRIMARY");
    CHECK(hdu.header_offset == 0);
    CHECK(hdu.header_area_bytes == 2880);
    CHECK(hdu.data_offset == 2880);
    CHECK(hdu.bitpix == 16);
    CHECK(hdu.naxis.size() == 2);
    CHECK(hdu.naxis[0] == 4);
    CHECK(hdu.naxis[1] == 3);
    CHECK(hdu.axis_product == 12);
    CHECK(hdu.data_bytes == 24); // |BITPIX|/8 * 1 * (0 + 12)
    CHECK(hdu.data_block_bytes == 2880);
    CHECK(report.input_bytes == 5760);
}

TEST_CASE(valid_multi_hdu_with_bintable_heap) {
    std::vector<std::uint8_t> file = buildValidMulti();
    Report report = validate(file);
    if (!report.ok()) {
        std::cerr << report.describe();
    }
    REQUIRE(report.ok());
    REQUIRE(report.hdus.size() == 4);
    CHECK(report.hdus[0].kind == "PRIMARY");
    CHECK(report.hdus[1].kind == "IMAGE");
    CHECK(report.hdus[2].kind == "TABLE");
    CHECK(report.hdus[3].kind == "BINTABLE");

    const HduInfo& table = report.hdus[3];
    CHECK(table.bitpix == 8);
    CHECK(table.naxis[0] == 28);
    CHECK(table.naxis[1] == 2);
    CHECK(table.pcount == 64);
    CHECK(table.gcount == 1);
    CHECK(table.tfields == 3);
    CHECK(table.axis_product == 56);
    CHECK(table.data_bytes == 120);
    CHECK(table.heap_base == 56); // THEAP default = NAXIS1*NAXIS2
    CHECK(table.columns.size() == 3);

    CHECK(table.columns[0].type_code == 'J');
    CHECK(!table.columns[0].variable_length);
    CHECK(table.columns[0].row_offset == 0);
    CHECK(table.columns[0].row_width == 4);

    CHECK(table.columns[1].type_code == 'J');
    CHECK(table.columns[1].variable_length);
    CHECK(table.columns[1].descriptor_kind == 'P');
    CHECK(table.columns[1].descriptor_bytes == 8);
    CHECK(table.columns[1].element_bytes == 4);
    CHECK(table.columns[1].row_offset == 4);
    CHECK(table.columns[1].row_width == 8);

    CHECK(table.columns[2].type_code == 'D');
    CHECK(table.columns[2].variable_length);
    CHECK(table.columns[2].descriptor_kind == 'Q');
    CHECK(table.columns[2].descriptor_bytes == 16);
    CHECK(table.columns[2].element_bytes == 8);
    CHECK(table.columns[2].row_offset == 12);
    CHECK(table.columns[2].row_width == 16);

    // 2 rows * 2 variable columns = 4 descriptors, all in bounds.
    CHECK(table.heap_cells_scanned == 4);
    CHECK(report.input_bytes == 4 * 5760);
}

TEST_CASE(valid_bintable_explicit_theap) {
    BintableTamper tamper;
    tamper.includeTheapCard = true;
    tamper.theap = 56; // explicit default-equivalent heap start
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    REQUIRE(report.ok());
    CHECK(report.hdus[1].heap_base == 56);
    CHECK(report.hdus[1].heap_cells_scanned == 4);
}

TEST_CASE(valid_bintable_theap_gap_is_accepted) {
    // Appendix B.1 style layout: main table 56 bytes, heap starts at THEAP
    // 2880, PCOUNT spans gap+heap (4920). Descriptor offsets are relative to
    // the heap start and must still validate.
    BintableTamper tamper;
    tamper.includeTheapCard = true;
    tamper.theap = 2880;
    tamper.pcount = 4920;
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    if (!report.ok()) {
        std::cerr << report.describe();
    }
    REQUIRE(report.ok());
    CHECK(report.hdus[1].heap_base == 2880);
    CHECK(report.hdus[1].data_bytes == 56 + 4920);
    CHECK(report.hdus[1].heap_cells_scanned == 4);
}

// ---------------------------------------------------------------------------
// Dimension / volume attacks
// ---------------------------------------------------------------------------

TEST_CASE(dimension_product_wrap_blocked) {
    Options options;
    options.max_dimension = std::numeric_limits<std::uint64_t>::max();
    Report report = validate(buildOverflowFixture(), options);
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::DimensionProductOverflow));
}

TEST_CASE(size_chain_overflow_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 64));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 4611686018427387904LL)); // 2^62
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>{});

    Options options;
    options.max_dimension = std::numeric_limits<std::uint64_t>::max();
    Report report = validate(builder.bytes(), options);
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::SizeOverflow));
}

TEST_CASE(huge_naxis_blocked_by_limit) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 9000000000000000000LL));
    builder.endHeader();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::DimensionTooLarge));
}

TEST_CASE(negative_dimension_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", -3));
    builder.endHeader();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::NegativeDimension));
}

TEST_CASE(quota_exceeded_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 16));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 4));
    builder.appendCard(intCard("NAXIS2", 3));
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>(24, 0));

    Options options;
    options.max_declared_data_bytes = 16;
    Report report = validate(builder.bytes(), options);
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::QuotaExceeded));
}

TEST_CASE(declared_size_beyond_remaining_bytes_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 100000));
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>(64, 0));

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::TruncatedDataBlock));
}

TEST_CASE(truncated_data_block_blocked) {
    for (std::size_t cut : {std::size_t{50}, std::size_t{300}}) {
        std::vector<std::uint8_t> file = buildValidMulti();
        Builder builder;
        builder.appendBytes(file);
        builder.truncateTail(cut);
        Report report = validate(builder.bytes());
        CHECK(!report.valid);
        CHECK(hasCode(report, ErrorCode::TruncatedDataBlock));
    }
}

// ---------------------------------------------------------------------------
// Keyword syntax / order smuggling
// ---------------------------------------------------------------------------

TEST_CASE(missing_end_card_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 2));
    builder.appendCard(intCard("NAXIS2", 2));
    // No END card; fill the single 2880 block with blank space cards.
    builder.padToBlockSpaces();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::MissingEndCard));
}

TEST_CASE(control_character_in_card_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 0));
    std::string hostile = makeCard("EVILKW", "'x'");
    hostile[15] = '\x01'; // control byte inside the 80-byte card image
    builder.appendCard(rawCard(hostile));
    builder.endHeader();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::ControlCharacter));
}

TEST_CASE(duplicate_conflicting_keyword_blocked) {
    Report report = validate(buildDuplicateFixture());
    CHECK(!report.valid);
    const ValidationError* error = report.findError(ErrorCode::DuplicateKeyword);
    REQUIRE(error != nullptr);
    CHECK(error->keyword == "BITPIX");

    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 4));
    builder.appendCard(intCard("NAXIS1", 8)); // duplicate axis declaration
    builder.endHeader();
    Report axisReport = validate(builder.bytes());
    CHECK(!axisReport.valid);
    CHECK(hasCode(axisReport, ErrorCode::DuplicateKeyword));
}

TEST_CASE(primary_keyword_order_violation_blocked) {
    // SIMPLE is not the first card.
    {
        Builder builder;
        builder.appendCard(intCard("BITPIX", 8));
        builder.appendCard(logicalCard("SIMPLE", true));
        builder.appendCard(intCard("NAXIS", 0));
        builder.endHeader();
        Report report = validate(builder.bytes());
        CHECK(!report.valid);
        CHECK(hasCode(report, ErrorCode::KeywordOrder));
    }
    // NAXIS appears before BITPIX in the canonical chain.
    {
        Builder builder;
        builder.appendCard(logicalCard("SIMPLE", true));
        builder.appendCard(intCard("NAXIS", 2));
        builder.appendCard(intCard("BITPIX", 8));
        builder.appendCard(intCard("NAXIS1", 4));
        builder.appendCard(intCard("NAXIS2", 3));
        builder.endHeader();
        builder.appendData(std::vector<std::uint8_t>(24, 0));
        Report report = validate(builder.bytes());
        CHECK(!report.valid);
        CHECK(hasCode(report, ErrorCode::KeywordOrder));
    }
}

TEST_CASE(illegal_bitpix_blocked) {
    for (long long bad : {12LL, -16LL, 0LL, 63LL}) {
        Builder builder;
        builder.appendCard(logicalCard("SIMPLE", true));
        builder.appendCard(intCard("BITPIX", bad));
        builder.appendCard(intCard("NAXIS", 0));
        builder.endHeader();
        Report report = validate(builder.bytes());
        CHECK(!report.valid);
        CHECK(hasCode(report, ErrorCode::IllegalBitpix));
    }
    // Every permitted value is accepted by the BITPIX check (other structure
    // is minimal but complete enough to reach the boundary).
    for (long long good : {8LL, 16LL, 32LL, 64LL, -32LL, -64LL}) {
        Builder builder;
        builder.appendCard(logicalCard("SIMPLE", true));
        builder.appendCard(intCard("BITPIX", good));
        builder.appendCard(intCard("NAXIS", 0));
        builder.endHeader();
        Report report = validate(builder.bytes());
        CHECK(!hasCode(report, ErrorCode::IllegalBitpix));
    }
}

TEST_CASE(bytes_after_end_card_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", true));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 0));
    builder.appendCard(endCard());
    // Smuggled card hiding in the supposed header padding.
    builder.appendCard(makeCard("SMUGGLE", "1"));
    builder.padToBlockSpaces();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::TrailingBytesAfterEnd));
}

TEST_CASE(malformed_card_separator_blocked) {
    std::string card = keywordField("SIMPLE") + "=T" +
                        std::string(70, ' '); // missing space after '='
    Builder builder;
    builder.appendCard(rawCard(card));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 0));
    builder.endHeader();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::MalformedCard));
}

TEST_CASE(unknown_xtension_blocked_by_default) {
    Builder builder;
    builder.appendCard(stringCard("XTENSION", "MYSTERY"));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 1));
    builder.appendCard(intCard("NAXIS1", 4));
    builder.endHeader();
    builder.appendData(std::vector<std::uint8_t>{1, 2, 3, 4});

    std::vector<std::uint8_t> mysteryFile = prependPrimary(builder.take());
    Report blocked = validate(mysteryFile);
    CHECK(!blocked.valid);
    CHECK(hasCode(blocked, ErrorCode::UnsupportedXtension));

    Options options;
    options.allow_unknown_extensions = true;
    Report allowed = validate(mysteryFile, options);
    CHECK(allowed.ok());
}

TEST_CASE(simple_false_blocked) {
    Builder builder;
    builder.appendCard(logicalCard("SIMPLE", false));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 0));
    builder.endHeader();

    Report report = validate(builder.bytes());
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::SimpleNotTrue));
}

TEST_CASE(duplicate_tform_blocked) {
    Builder extension;
    extension.appendCard(stringCard("XTENSION", "BINTABLE"));
    extension.appendCard(intCard("BITPIX", 8));
    extension.appendCard(intCard("NAXIS", 2));
    extension.appendCard(intCard("NAXIS1", 16));
    extension.appendCard(intCard("NAXIS2", 1));
    extension.appendCard(intCard("PCOUNT", 0));
    extension.appendCard(intCard("GCOUNT", 1));
    extension.appendCard(intCard("TFIELDS", 2));
    extension.appendCard(stringCard("TFORM1", "J"));
    extension.appendCard(stringCard("TFORM2", "PJ"));
    extension.appendCard(stringCard("TFORM2", "QD")); // duplicate index
    extension.endHeader();
    extension.appendData(std::vector<std::uint8_t>(16, 0));

    Report report = validate(prependPrimary(extension.take()));
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::DuplicateKeyword));
}

TEST_CASE(theap_policy_violations_blocked) {
    {
        BintableTamper tamper;
        tamper.includeTheapCard = true;
        tamper.theap = 56;
        tamper.pcount = 0; // THEAP must not be used without a heap
        Report report = validate(prependPrimary(buildBintableHdu(tamper)));
        CHECK(!report.valid);
        CHECK(hasCode(report, ErrorCode::TheapWithoutHeap));
    }
    {
        BintableTamper tamper;
        tamper.includeTheapCard = true;
        tamper.theap = -1; // negative offset
        tamper.pcount = 64;
        Report report = validate(prependPrimary(buildBintableHdu(tamper)));
        CHECK(!report.valid);
        CHECK(hasCode(report, ErrorCode::NegativeKeywordValue));
    }
}

// ---------------------------------------------------------------------------
// BINTABLE heap attacks
// ---------------------------------------------------------------------------

TEST_CASE(heap_offset_beyond_pcount_blocked) {
    BintableTamper tamper;
    tamper.overrideRow0POffset = true;
    tamper.row0POffset = 9999;
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    CHECK(!report.valid);
    const ValidationError* error =
        report.findError(ErrorCode::HeapArrayOutOfBounds);
    REQUIRE(error != nullptr);
    CHECK(error->keyword == "TFORM2");
}

TEST_CASE(heap_negative_p_offset_blocked) {
    BintableTamper tamper;
    tamper.overrideRow0POffset = true;
    tamper.row0POffset = 0xFFFFFFFFu; // int32 = -1
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::HeapNegativeDescriptor));
}

TEST_CASE(heap_negative_q_count_blocked) {
    BintableTamper tamper;
    tamper.overrideRow0QCount = true;
    tamper.row0QCount = 0xFFFFFFFFFFFFFFFFULL; // int64 = -1
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::HeapNegativeDescriptor));
}

TEST_CASE(heap_count_mul_overflow_blocked) {
    BintableTamper tamper;
    tamper.overrideRow0QCount = true;
    tamper.row0QCount = 0x7FFFFFFFFFFFFFFFULL; // INT64_MAX * 8 overflows
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::HeapCountOverflow));
}

TEST_CASE(heap_cross_hdu_theap_tamper_blocked) {
    BintableTamper tamper;
    tamper.includeTheapCard = true;
    tamper.theap = 2880; // heap base pushed into the next 2880 block
    tamper.pcount = 64;
    Report report = validate(prependPrimary(buildBintableHdu(tamper)));
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::TheapOutOfRange));
    CHECK(hasCode(report, ErrorCode::HeapArrayOutOfBounds));
}

TEST_CASE(heap_descriptor_wrap_offset_blocked) {
    // QI column (element size 2): count=2^62+1 gives array bytes
    // 2^63+2; offset=INT64_MAX makes offset+bytes exceed UINT64_MAX.
    // The checked add must flag HeapOffsetOverflow instead of wrapping.
    Builder builder;
    builder.appendCard(stringCard("XTENSION", "BINTABLE"));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 16));
    builder.appendCard(intCard("NAXIS2", 1));
    builder.appendCard(intCard("PCOUNT", 64));
    builder.appendCard(intCard("GCOUNT", 1));
    builder.appendCard(intCard("TFIELDS", 1));
    builder.appendCard(stringCard("TFORM1", "QI"));
    builder.endHeader();
    std::vector<std::uint8_t> data(16 + 64, 0);
    writeBe64(data.data() + 0, 0x4000000000000001ULL); // count
    writeBe64(data.data() + 8, 0x7FFFFFFFFFFFFFFFULL); // offset = INT64_MAX
    builder.appendData(data);

    Options options;
    options.max_dimension = std::numeric_limits<std::uint64_t>::max();
    Report report = validate(prependPrimary(builder.take()), options);
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::HeapOffsetOverflow));
}

TEST_CASE(heap_huge_offset_blocked) {
    // A positive but enormous Q offset with a small payload fails the
    // PCOUNT bounds check before any wrap can matter.
    Builder builder;
    builder.appendCard(stringCard("XTENSION", "BINTABLE"));
    builder.appendCard(intCard("BITPIX", 8));
    builder.appendCard(intCard("NAXIS", 2));
    builder.appendCard(intCard("NAXIS1", 16));
    builder.appendCard(intCard("NAXIS2", 1));
    builder.appendCard(intCard("PCOUNT", 64));
    builder.appendCard(intCard("GCOUNT", 1));
    builder.appendCard(intCard("TFIELDS", 1));
    builder.appendCard(stringCard("TFORM1", "QD"));
    builder.endHeader();
    std::vector<std::uint8_t> data(16 + 64, 0);
    writeBe64(data.data() + 0, 1);                          // count
    writeBe64(data.data() + 8, 0x7FFFFFFFFFFFFFF0ULL);     // huge offset
    builder.appendData(data);

    Report report = validate(prependPrimary(builder.take()));
    CHECK(!report.valid);
    CHECK(hasCode(report, ErrorCode::HeapArrayOutOfBounds));
}

// ---------------------------------------------------------------------------
// API / file / robustness
// ---------------------------------------------------------------------------

TEST_CASE(null_and_empty_inputs) {
    Report empty = validate(nullptr, 0);
    CHECK(!empty.valid);
    CHECK(hasCode(empty, ErrorCode::EmptyInput));

    Report nullPointer = validate(nullptr, 4);
    CHECK(!nullPointer.valid);
    CHECK(hasCode(nullPointer, ErrorCode::NullInput));

    std::vector<std::uint8_t> zero;
    Report vectorEmpty = validate(zero);
    CHECK(!vectorEmpty.valid);
    CHECK(hasCode(vectorEmpty, ErrorCode::EmptyInput));
}

TEST_CASE(validate_file_roundtrip) {
    const char* tmpDirectory = std::getenv("TMPDIR");
    std::string path = (tmpDirectory != nullptr && *tmpDirectory != '\0')
                           ? std::string(tmpDirectory) +
                                 "/fits_guard_unit_roundtrip.fits"
                           : "fits_guard_unit_roundtrip.fits";

    std::vector<std::uint8_t> file = buildValidMulti();
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        REQUIRE(output.is_open());
        output.write(reinterpret_cast<const char*>(file.data()),
                      static_cast<std::streamsize>(file.size()));
    }

    Report report = validateFile(path);
    if (!report.ok()) {
        std::cerr << report.describe();
    }
    REQUIRE(report.ok());
    CHECK(report.hdus.size() == 4);
    std::remove(path.c_str());
}

TEST_CASE(random_and_mutated_inputs_do_not_crash) {
    std::mt19937 rng(20261207u);

    for (int iteration = 0; iteration < 400; ++iteration) {
        std::size_t length = static_cast<std::size_t>(rng() % 6000);
        std::vector<std::uint8_t> buffer(length);
        for (std::uint8_t& byte : buffer) {
            byte = static_cast<std::uint8_t>(rng() & 0xFF);
        }
        Report report = validate(buffer);
        CHECK(report.valid == report.errors.empty());
    }

    std::vector<std::uint8_t> base = buildValidMulti();
    for (int iteration = 0; iteration < 600; ++iteration) {
        std::vector<std::uint8_t> mutated = base;
        int mutations = 1 + static_cast<int>(rng() % 4);
        for (int m = 0; m < mutations; ++m) {
            std::size_t position = rng() % mutated.size();
            mutated[position] = static_cast<std::uint8_t>(rng() & 0xFF);
        }
        if (rng() % 3 == 0) {
            mutated.resize(mutated.size() - (rng() % 500));
        }
        Report report = validate(mutated);
        CHECK(report.valid == report.errors.empty());
    }
}

int main() {
    int failuresBefore = g_failures;
    for (const testfw::TestCase& testCase : testfw::cases()) {
        std::cout << "[ RUN  ] " << testCase.name << '\n';
        try {
            testCase.function();
        } catch (const std::exception& ex) {
            ++g_failures;
            std::cerr << "  UNCAUGHT EXCEPTION in " << testCase.name << ": "
                      << ex.what() << '\n';
        } catch (...) {
            ++g_failures;
            std::cerr << "  UNKNOWN EXCEPTION in " << testCase.name << '\n';
        }
        std::cout << "[ DONE ] " << testCase.name << '\n';
    }
    std::cout << "\n" << g_checks << " checks, " << g_failures
              << " failures\n";
    (void)failuresBefore;
    return g_failures == 0 ? 0 : 1;
}
