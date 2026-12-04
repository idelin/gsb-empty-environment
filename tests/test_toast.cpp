// Comprehensive tests for the embeddable TOAST library.
// Covers: PGLZ round-trip, 18-byte pointer wire format, chunk splitting and
// O(1) range reads, boundary conditions, the four strategies mixed greedy
// schedule, minimum-gain compression fallback, MAIN last-resort behaviour,
// update value_id reuse and reference-counted cleanup, and row image codec.

#include "toast/chunk_store.h"
#include "toast/engine.h"
#include "toast/pglz.h"
#include "toast/pointer.h"
#include "toast/row_codec.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

using namespace toast;

namespace {

int g_checks = 0;
int g_failures = 0;

template <typename A, typename B>
void checkEq(const char* file, int line, const char* exprA, const char* exprB,
             const A& actual, const B& expected) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::printf("  [FAIL] %s:%d: %s == %s\n", file, line, exprA, exprB);
    }
}

#define CHECK(cond)                                                                 \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(cond)) {                                                              \
            ++g_failures;                                                           \
            std::printf("  [FAIL] %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
        }                                                                           \
    } while (0)

#define CHECK_EQ(actual, expected) \
    ::checkEq(__FILE__, __LINE__, #actual, #expected, (actual), (expected))

#define CHECK_THROWS_CODE(expr, expectedCode)                                  \
    do {                                                                       \
        bool thrown = false;                                                   \
        ErrorCode observed = ErrorCode::Internal;                              \
        try {                                                                  \
            (void)(expr);                                                      \
        } catch (const ToastError& error) {                                    \
            thrown = true;                                                     \
            observed = error.code();                                           \
        }                                                                      \
        ++g_checks;                                                            \
        if (!thrown) {                                                         \
            ++g_failures;                                                      \
            std::printf("  [FAIL] %s:%d: expected ToastError from %s\n",        \
                        __FILE__, __LINE__, #expr);                            \
        } else if (observed != (expectedCode)) {                               \
            ++g_failures;                                                      \
            std::printf("  [FAIL] %s:%d: expected error code %d, got %d\n",    \
                        __FILE__, __LINE__, static_cast<int>(expectedCode),     \
                        static_cast<int>(observed));                            \
        }                                                                      \
    } while (0)

#define RUN_TEST(name)                                                         \
    do {                                                                       \
        std::printf("== %s\n", #name);                                         \
        try {                                                                  \
            name();                                                            \
        } catch (const std::exception& error) {                                \
            ++g_failures;                                                      \
            std::printf("  [FATAL] %s threw uncaught exception: %s\n", #name,  \
                        error.what());                                         \
        }                                                                      \
    } while (0)

Bytes filledBytes(std::size_t size, std::uint8_t value) {
    return Bytes(size, value);
}

// Highly compressible payload: repeating a fixed textual unit.
Bytes makeRepeated(std::size_t size, const std::string& unit) {
    Bytes result(size);
    for (std::size_t i = 0; i < size; ++i) {
        result[i] = static_cast<std::uint8_t>(
            static_cast<unsigned char>(unit[i % unit.size()]));
    }
    return result;
}

// Deterministic pseudo-random payload (xorshift32): effectively incompressible.
Bytes makeRandom(std::size_t size, std::uint32_t seed) {
    Bytes result(size);
    std::uint32_t state = (seed == 0u) ? 0x12345678u : seed;
    for (std::size_t i = 0; i < size; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        result[i] = static_cast<std::uint8_t>(state & 0xFFu);
    }
    return result;
}

Bytes substringOf(const Bytes& source, std::size_t offset, std::size_t length) {
    return Bytes(source.begin() + static_cast<std::ptrdiff_t>(offset),
                 source.begin() +
                     static_cast<std::ptrdiff_t>(offset + length));
}

const std::string kLongUnit =
    "The quick brown fox jumps over the lazy dog. "
    "TOAST slices keep large columns off the heap page! 0123456789 ";
const std::string kShortUnit = "ABCDEFGH-0123456789-";

void test_pglz_roundtrip_and_ratio() {
    const std::size_t sizes[] = {0u, 1u, 2u, 3u, 7u, 64u, 100u, 1000u,
                                 5000u, 50000u, 300000u};
    for (std::size_t size : sizes) {
        Bytes raw = makeRepeated(size, kLongUnit);
        Bytes stream = pglz::compress(raw);
        Bytes restored = pglz::decompress(stream, raw.size());
        CHECK_EQ(restored.size(), raw.size());
        CHECK(restored == raw);
    }

    // Literal-heavy / random data also round-trips.
    for (std::size_t size : {1000u, 10000u, 50000u}) {
        Bytes raw = makeRandom(size, static_cast<std::uint32_t>(size + 1u));
        Bytes stream = pglz::compress(raw);
        CHECK(pglz::decompress(stream, raw.size()) == raw);
        CHECK(!pglz::meetsMinGain(raw.size(), stream.size(), 0.25));
    }

    // Repetitive data must beat the 25% minimum-gain bar by a wide margin.
    Bytes repetitive = makeRepeated(50000u, kLongUnit);
    Bytes compressed = pglz::compress(repetitive);
    CHECK(compressed.size() * 4u < repetitive.size());
    CHECK(pglz::meetsMinGain(repetitive.size(), compressed.size(), 0.25));
    CHECK(pglz::decompress(compressed, repetitive.size()) == repetitive);

    // Empty stream semantics.
    CHECK(pglz::compress(Bytes{}).empty());
    CHECK(pglz::decompress(Bytes{}, 0u).empty());
    CHECK_THROWS_CODE(pglz::decompress(Bytes{}, 4u), ErrorCode::CorruptData);

    // Truncated stream with a known expected size is corrupt.
    Bytes big = makeRepeated(20000u, kShortUnit);
    Bytes stream = pglz::compress(big);
    Bytes truncated(stream.begin(), stream.begin() + 12);
    CHECK_THROWS_CODE(pglz::decompress(truncated, big.size()),
                      ErrorCode::CorruptData);

    // Hand-built invalid match: offset before output start.
    const std::uint8_t badMatch[] = {0x01u, 0x00u, 0x05u};
    CHECK_THROWS_CODE(
        pglz::decompress(badMatch, sizeof(badMatch), 8u),
        ErrorCode::CorruptData);

    // Maximum window distance 4096: 4096 literal 'A' bytes (512 groups of
    // 8) followed by a match token encoding distance 4096, length 3
    // (encodedOffset=4095 -> b0=0xF0, b1=0xFF). The decoder must resolve
    // offset = 4095 + 1 and copy the first three bytes.
    Bytes maxOffsetStream;
    maxOffsetStream.reserve(512u * 9u + 3u);
    for (int group = 0; group < 512; ++group) {
        maxOffsetStream.push_back(0x00u);  // control: 8 literals
        for (int item = 0; item < 8; ++item) {
            maxOffsetStream.push_back(0x41u);
        }
    }
    maxOffsetStream.push_back(0x01u);  // control: item 0 is a match
    maxOffsetStream.push_back(0xF0u);  // offset high nibble 0xF, len code 0
    maxOffsetStream.push_back(0xFFu);  // offset low byte 0xFF
    Bytes maxOffsetOutput = pglz::decompress(maxOffsetStream, 4099u);
    CHECK_EQ(maxOffsetOutput.size(), 4099u);
    CHECK(maxOffsetOutput == Bytes(4099u, static_cast<std::uint8_t>(0x41u)));

    // Wrong expected size is rejected.
    Bytes small = makeRepeated(100u, kShortUnit);
    Bytes smallStream = pglz::compress(small);
    CHECK_THROWS_CODE(pglz::decompress(smallStream, small.size() + 1u),
                      ErrorCode::CorruptData);
}

void test_pointer_wire_format() {
    ToastPointer pointer;
    pointer.rawSize = 0x11223344u;
    pointer.extSize = 0x55667788u;
    pointer.valueId = 0x99AABBCCu;
    pointer.toastRelId = 0x01020304u;
    pointer.algo = CompressionAlgo::Pglz;

    Bytes wire = pointer.encode();
    CHECK_EQ(wire.size(), ToastPointer::WIRE_SIZE);
    CHECK_EQ(static_cast<int>(wire[0]), static_cast<int>(ToastPointer::kMagic));
    CHECK_EQ(static_cast<int>(wire[1]), static_cast<int>(CompressionAlgo::Pglz));
    // Little-endian field ordering.
    CHECK_EQ(wire[2], 0x44u);
    CHECK_EQ(wire[3], 0x33u);
    CHECK_EQ(wire[4], 0x22u);
    CHECK_EQ(wire[5], 0x11u);
    CHECK_EQ(wire[14], 0x04u);
    CHECK_EQ(wire[17], 0x01u);

    ToastPointer decoded = ToastPointer::decode(ByteView(wire));
    CHECK(decoded == pointer);
    CHECK(decoded.isWellFormed());

    Bytes shortWire(wire.begin(), wire.end() - 1);
    CHECK_THROWS_CODE(ToastPointer::decode(ByteView(shortWire)),
                      ErrorCode::CorruptData);

    Bytes badMagic = wire;
    badMagic[0] = 0x00u;
    CHECK_THROWS_CODE(ToastPointer::decode(ByteView(badMagic)),
                      ErrorCode::CorruptData);

    Bytes badAlgo = wire;
    badAlgo[1] = 9u;
    CHECK_THROWS_CODE(ToastPointer::decode(ByteView(badAlgo)),
                      ErrorCode::CorruptData);
}

void test_chunk_splitting_and_range_reads() {
    ToastChunkTable table(/*toastRelId=*/7u, /*maxChunkSize=*/1996u);
    const Bytes data = makeRandom(5000u, 42u);

    ToastPointer pointer = table.insertExternal(data, CompressionAlgo::None,
                                               static_cast<std::uint32_t>(data.size()));
    CHECK_EQ(pointer.valueId, 1u);
    CHECK_EQ(pointer.toastRelId, 7u);
    CHECK_EQ(pointer.rawSize, 5000u);
    CHECK_EQ(pointer.extSize, 5000u);
    CHECK(pointer.algo == CompressionAlgo::None);
    CHECK_EQ(table.chunkCount(pointer.valueId), 3u);
    CHECK(table.hasChunk(pointer.valueId, 0u));
    CHECK(table.hasChunk(pointer.valueId, 1u));
    CHECK(table.hasChunk(pointer.valueId, 2u));
    CHECK(!table.hasChunk(pointer.valueId, 3u));
    CHECK_EQ(table.chunkRowCount(), 3u);

    // Fixed chunk boundaries: 1996 + 1996 + 1008.
    CHECK(table.readExtRange(pointer, 0u, 1996u) ==
          substringOf(data, 0u, 1996u));
    CHECK(table.readExtRange(pointer, 1996u, 1996u) ==
          substringOf(data, 1996u, 1996u));
    CHECK(table.readExtRange(pointer, 3992u, 1008u) ==
          substringOf(data, 3992u, 1008u));
    CHECK(table.readExtAll(pointer) == data);

    // A range crossing a chunk boundary loads exactly two chunks.
    table.resetChunkLoads();
    Bytes crossing = table.readExtRange(pointer, 1900u, 200u);
    CHECK(crossing == substringOf(data, 1900u, 200u));
    CHECK_EQ(table.chunkLoads(), 2u);

    table.resetChunkLoads();
    CHECK(table.readExtRange(pointer, 0u, 10u) == substringOf(data, 0u, 10u));
    CHECK_EQ(table.chunkLoads(), 1u);

    // O(1) localization near the tail of a larger value: the start chunk is
    // found by division and only that one chunk is loaded.
    const Bytes big = makeRandom(10000u, 7u);
    ToastPointer bigPointer =
        table.insertExternal(big, CompressionAlgo::None,
                             static_cast<std::uint32_t>(big.size()));
    CHECK_EQ(bigPointer.valueId, 2u);
    CHECK_EQ(table.chunkCount(bigPointer.valueId), 6u);  // 1996*5 + 20
    table.resetChunkLoads();
    Bytes tail = table.readExtRange(bigPointer, 9990u, 10u);
    CHECK(tail == substringOf(big, 9990u, 10u));
    CHECK_EQ(table.chunkLoads(), 1u);

    // Boundary conditions.
    CHECK(table.readExtRange(pointer, 5000u, 0u).empty());
    CHECK_THROWS_CODE(table.readExtRange(pointer, 5000u, 1u),
                      ErrorCode::OutOfRange);
    CHECK_THROWS_CODE(table.readExtRange(pointer, 0u, 5001u),
                      ErrorCode::OutOfRange);
    CHECK_THROWS_CODE(table.readExtRange(pointer, 4999u, 2u),
                      ErrorCode::OutOfRange);
    CHECK_THROWS_CODE(table.readExtRange(pointer, 0xFFFFFFFFu, 1u),
                      ErrorCode::OutOfRange);

    // Reference lifecycle at table level.
    CHECK_EQ(table.refCount(pointer.valueId), 1);
    table.retain(pointer.valueId);
    CHECK_EQ(table.refCount(pointer.valueId), 2);
    CHECK(!table.release(pointer.valueId));
    CHECK_EQ(table.refCount(pointer.valueId), 1);
    CHECK(table.release(pointer.valueId));
    CHECK(!table.contains(pointer.valueId));
    CHECK_EQ(table.chunkRowCount(), 6u);  // value 2's six chunks remain
    CHECK_THROWS_CODE(table.release(pointer.valueId), ErrorCode::InvalidArgument);
}

void test_engine_substring_boundaries() {
    ToastEngine engine;
    const Bytes data = makeRandom(4492u, 99u);  // 2*1996 + 500
    std::vector<ColumnInput> input;
    input.push_back({StorageStrategy::External, data, false});
    EncodedRow row = engine.encodeRow(input);
    RowGuard guard(engine, row);
    CHECK_EQ(row.status, EncodeStatus::Ok);
    const EncodedColumn& column = row.columns[0];
    CHECK(column.kind == ColumnKind::External);

    CHECK(engine.readSubstring(column, 0u, 4492u) == data);
    CHECK(engine.readSubstring(column, 0u, 1u) == substringOf(data, 0u, 1u));
    CHECK(engine.readSubstring(column, 4491u, 1u) ==
          substringOf(data, 4491u, 1u));
    CHECK(engine.readSubstring(column, 4492u, 0u).empty());

    CHECK_THROWS_CODE(engine.readSubstring(column, 4492u, 1u),
                      ErrorCode::OutOfRange);
    CHECK_THROWS_CODE(engine.readSubstring(column, 4493u, 0u),
                      ErrorCode::OutOfRange);
    CHECK_THROWS_CODE(engine.readSubstring(column, 100u, 4400u),
                      ErrorCode::OutOfRange);
    CHECK_THROWS_CODE(engine.readSubstring(column, 0xFFFFFFFFu, 0u),
                      ErrorCode::OutOfRange);

    // Deterministic sweep of random-ish intervals across chunk boundaries.
    const std::uint32_t offsets[] = {0u, 1u, 1995u, 1996u, 1997u, 3991u,
                                     3992u, 3993u, 4490u, 4491u};
    const std::uint32_t lengths[] = {1u, 2u, 96u, 104u, 1996u, 500u, 4492u};
    for (std::uint32_t offset : offsets) {
        for (std::uint32_t length : lengths) {
            const std::uint64_t end =
                static_cast<std::uint64_t>(offset) + length;
            if (end > 4492u) {
                continue;
            }
            Bytes got = engine.readSubstring(column, offset, length);
            CHECK(got == substringOf(data, offset, length));
        }
    }

    // Inline raw columns support direct slicing with the same bounds rules.
    const Bytes small = makeRepeated(300u, kShortUnit);
    std::vector<ColumnInput> inlineInput;
    inlineInput.push_back({StorageStrategy::Plain, small, false});
    EncodedRow inlineRow = engine.encodeRow(inlineInput);
    RowGuard inlineGuard(engine, inlineRow);
    CHECK(inlineRow.columns[0].kind == ColumnKind::InlineRaw);
    CHECK(engine.readSubstring(inlineRow.columns[0], 10u, 20u) ==
          substringOf(small, 10u, 20u));
    CHECK_THROWS_CODE(engine.readSubstring(inlineRow.columns[0], 300u, 1u),
                      ErrorCode::OutOfRange);
}

void test_no_trigger_keeps_everything_inline() {
    ToastEngine engine;
    const Bytes plain = makeRepeated(120u, kShortUnit);
    const Bytes extended = makeRepeated(400u, kLongUnit);
    const Bytes main = makeRepeated(300u, kLongUnit);
    std::vector<ColumnInput> row;
    row.push_back({StorageStrategy::Plain, plain, false});
    row.push_back({StorageStrategy::Extended, extended, false});
    row.push_back({StorageStrategy::Main, main, false});

    EncodedRow encoded = engine.encodeRow(row);
    RowGuard guard(engine, encoded);
    CHECK_EQ(encoded.status, EncodeStatus::Ok);
    CHECK_EQ(encoded.storedSize(), static_cast<std::uint64_t>(820u));
    CHECK_EQ(engine.toastTable().insertCalls(), 0u);
    for (const EncodedColumn& column : encoded.columns) {
        CHECK(column.kind == ColumnKind::InlineRaw);
    }
    CHECK(engine.readColumn(encoded.columns[1]) == extended);
}

void test_four_strategy_mixed_schedule() {
    ToastEngine engine;  // threshold/target 2000, chunk 1996, gain 0.25.

    const Bytes plainPayload = makeRepeated(800u, "PLAIN-do-not-compress!-");
    const Bytes extendedPayload = makeRepeated(6000u, kLongUnit);
    const Bytes externalPayload = makeRandom(5000u, 7u);
    const Bytes mainPayload = makeRepeated(4000u, kShortUnit);

    // The EXTENDED payload genuinely clears the 25% gain bar.
    Bytes extendedStream = pglz::compress(extendedPayload);
    CHECK(pglz::meetsMinGain(extendedPayload.size(), extendedStream.size(), 0.25));

    std::vector<ColumnInput> row;
    row.push_back({StorageStrategy::Plain, plainPayload, false});
    row.push_back({StorageStrategy::Extended, extendedPayload, false});
    row.push_back({StorageStrategy::External, externalPayload, false});
    row.push_back({StorageStrategy::Main, mainPayload, false});

    EncodedRow encoded = engine.encodeRow(row);

    CHECK_EQ(encoded.status, EncodeStatus::Ok);
    CHECK(encoded.storedSize() <= 2000u);

    // PLAIN: untouched, raw inline, even though the payload is repetitive.
    CHECK(encoded.columns[0].strategy == StorageStrategy::Plain);
    CHECK(encoded.columns[0].kind == ColumnKind::InlineRaw);
    CHECK(encoded.columns[0].inlineBytes == plainPayload);

    // EXTENDED: compression accepted and kept inline because the biggest
    // column (EXTERNAL) was externalized first and made the row fit.
    CHECK(encoded.columns[1].strategy == StorageStrategy::Extended);
    CHECK(encoded.columns[1].kind == ColumnKind::InlineCompressed);
    CHECK(encoded.columns[1].inlineAlgo == CompressionAlgo::Pglz);
    CHECK(encoded.columns[1].storedSize() < extendedPayload.size());
    CHECK(engine.readColumn(encoded.columns[1]) == extendedPayload);

    // EXTERNAL: raw out-of-line chunks; it was the largest column and thus
    // the first greedy externalization (value_id 1).
    CHECK(encoded.columns[2].strategy == StorageStrategy::External);
    CHECK(encoded.columns[2].kind == ColumnKind::External);
    const ToastPointer& externalPointer = encoded.columns[2].pointer;
    CHECK_EQ(externalPointer.valueId, 1u);
    CHECK_EQ(externalPointer.toastRelId, 1u);
    CHECK_EQ(externalPointer.rawSize, 5000u);
    CHECK_EQ(externalPointer.extSize, 5000u);
    CHECK(externalPointer.algo == CompressionAlgo::None);
    CHECK_EQ(engine.toastTable().chunkCount(externalPointer.valueId), 3u);
    CHECK(engine.readColumn(encoded.columns[2]) == externalPayload);

    // Main: compression allowed and accepted; stays inline because the row
    // already reached the target before MAIN had to be externalized.
    CHECK(encoded.columns[3].strategy == StorageStrategy::Main);
    CHECK(encoded.columns[3].kind == ColumnKind::InlineCompressed);
    CHECK(engine.readColumn(encoded.columns[3]) == mainPayload);

    // Exactly one TOAST value with three chunks was written.
    CHECK_EQ(engine.toastTable().insertCalls(), 1u);
    CHECK_EQ(engine.toastTable().chunksWritten(), 3u);

    // Chunk-local substring on the EXTERNAL column loads only covering chunks.
    engine.toastTable().resetChunkLoads();
    Bytes piece = engine.readSubstring(encoded.columns[2], 2500u, 2000u);
    CHECK(piece == substringOf(externalPayload, 2500u, 2000u));
    CHECK_EQ(engine.toastTable().chunkLoads(), 2u);  // seq 1 and 2

    // Cleanup via RAII guard.
    {
        RowGuard guard(engine, encoded);
    }
    CHECK_EQ(engine.toastTable().valueCount(), 0u);
    CHECK_EQ(engine.toastTable().chunkRowCount(), 0u);
    CHECK(encoded.released);
}

void test_greedy_descending_externalization_order() {
    ToastEngine engine;
    const Bytes c0 = makeRandom(3000u, 1u);
    const Bytes c1 = makeRandom(5000u, 2u);
    const Bytes c2 = makeRandom(2000u, 3u);

    std::vector<ColumnInput> row;
    row.push_back({StorageStrategy::External, c0, false});
    row.push_back({StorageStrategy::External, c1, false});
    row.push_back({StorageStrategy::External, c2, false});

    EncodedRow encoded = engine.encodeRow(row);
    RowGuard guard(engine, encoded);
    CHECK_EQ(encoded.status, EncodeStatus::Ok);

    // Descending current size order: 5000 -> id1 (column 1),
    // 3000 -> id2 (column 0), 2000 -> id3 (column 2).
    CHECK_EQ(encoded.columns[0].pointer.valueId, 2u);
    CHECK_EQ(encoded.columns[1].pointer.valueId, 1u);
    CHECK_EQ(encoded.columns[2].pointer.valueId, 3u);

    CHECK_EQ(engine.toastTable().chunkCount(1u), 3u);  // 5000 -> 3 chunks
    CHECK_EQ(engine.toastTable().chunkCount(2u), 2u);  // 3000 -> 2 chunks
    CHECK_EQ(engine.toastTable().chunkCount(3u), 2u);  // 2000 -> 2 chunks
    CHECK_EQ(encoded.storedSize(), 54u);               // 3 * 18-byte pointers
    CHECK_EQ(engine.toastTable().insertCalls(), 3u);

    CHECK(engine.readColumn(encoded.columns[0]) == c0);
    CHECK(engine.readColumn(encoded.columns[1]) == c1);
    CHECK(engine.readColumn(encoded.columns[2]) == c2);
}

void test_main_last_resort_and_gain_fallback() {
    // Scenario A: EXTERNAL column is processed first; the MAIN column is
    // incompressible (gain below 25%) so compression is abandoned and the
    // raw payload is externalized only after the EXTERNAL column is done.
    {
        ToastEngine engine;
        const Bytes externalPayload = makeRandom(1200u, 11u);
        const Bytes mainPayload = makeRandom(5000u, 22u);

        std::vector<ColumnInput> row;
        row.push_back({StorageStrategy::External, externalPayload, false});
        row.push_back({StorageStrategy::Main, mainPayload, false});

        EncodedRow encoded = engine.encodeRow(row);
        RowGuard guard(engine, encoded);
        CHECK_EQ(encoded.status, EncodeStatus::Ok);

        CHECK(encoded.columns[0].kind == ColumnKind::External);
        CHECK_EQ(encoded.columns[0].pointer.valueId, 1u);
        CHECK_EQ(engine.toastTable().chunkCount(1u), 1u);

        CHECK(encoded.columns[1].kind == ColumnKind::External);
        CHECK_EQ(encoded.columns[1].pointer.valueId, 2u);  // MAIN after EXTERNAL
        CHECK(encoded.columns[1].pointer.algo == CompressionAlgo::None);
        CHECK_EQ(encoded.columns[1].pointer.rawSize, 5000u);
        CHECK_EQ(encoded.columns[1].pointer.extSize, 5000u);
        CHECK_EQ(engine.toastTable().chunkCount(2u), 3u);
        CHECK(engine.readColumn(encoded.columns[1]) == mainPayload);
    }

    // Scenario B: MAIN payload compresses well (accepted) but the tuned tiny
    // target still forces its out-of-line storage as the last resort; the
    // compressed PGLZ stream is what gets sliced.
    {
        ToastConfig config;
        config.tupleThreshold = 2000u;
        config.tupleTarget = 64u;
        ToastEngine engine(config);

        const Bytes externalPayload = makeRandom(3000u, 33u);
        const Bytes mainPayload = makeRepeated(8000u, kLongUnit);
        const Bytes expectedStream = pglz::compress(mainPayload);
        CHECK(pglz::meetsMinGain(mainPayload.size(), expectedStream.size(), 0.25));

        std::vector<ColumnInput> row;
        row.push_back({StorageStrategy::External, externalPayload, false});
        row.push_back({StorageStrategy::Main, mainPayload, false});

        EncodedRow encoded = engine.encodeRow(row);
        RowGuard guard(engine, encoded);
        CHECK_EQ(encoded.status, EncodeStatus::Ok);

        CHECK_EQ(encoded.columns[0].pointer.valueId, 1u);
        CHECK(encoded.columns[1].kind == ColumnKind::External);
        CHECK_EQ(encoded.columns[1].pointer.valueId, 2u);
        CHECK(encoded.columns[1].pointer.algo == CompressionAlgo::Pglz);
        CHECK_EQ(encoded.columns[1].pointer.rawSize, 8000u);
        CHECK_EQ(encoded.columns[1].pointer.extSize,
                 static_cast<std::uint32_t>(expectedStream.size()));
        CHECK(engine.toastTable().readExtAll(encoded.columns[1].pointer) ==
              expectedStream);
        CHECK(engine.readColumn(encoded.columns[1]) == mainPayload);
        const std::uint32_t expectedChunks =
            (static_cast<std::uint32_t>(expectedStream.size()) + 1995u) /
            1996u;
        CHECK_EQ(engine.toastTable().chunkCount(2u), expectedChunks);
    }

    // Scenario C: EXTENDED with insufficient compression gain keeps the raw
    // payload inline when the target is high enough that no externalization
    // is required after the compression sweep.
    {
        ToastConfig config;
        config.tupleThreshold = 2000u;
        config.tupleTarget = 5000u;
        ToastEngine engine(config);
        const Bytes lowGain = makeRandom(2500u, 5u);

        std::vector<ColumnInput> row;
        row.push_back({StorageStrategy::Extended, lowGain, false});
        EncodedRow encoded = engine.encodeRow(row);
        RowGuard guard(engine, encoded);
        CHECK_EQ(encoded.status, EncodeStatus::Ok);
        CHECK(encoded.columns[0].kind == ColumnKind::InlineRaw);
        CHECK(encoded.columns[0].inlineBytes == lowGain);
        CHECK_EQ(engine.toastTable().insertCalls(), 0u);
    }

    // Scenario D: EXTENDED low-gain column under pressure is externalized
    // uncompressed (compression explicitly abandoned).
    {
        ToastEngine engine;
        const Bytes lowGain = makeRandom(4000u, 6u);
        std::vector<ColumnInput> row;
        row.push_back({StorageStrategy::Extended, lowGain, false});
        EncodedRow encoded = engine.encodeRow(row);
        RowGuard guard(engine, encoded);
        CHECK(encoded.columns[0].kind == ColumnKind::External);
        CHECK(encoded.columns[0].pointer.algo == CompressionAlgo::None);
        CHECK_EQ(encoded.columns[0].pointer.extSize, 4000u);
        CHECK(engine.readColumn(encoded.columns[0]) == lowGain);
    }
}

void test_plain_never_offloaded_residual() {
    ToastEngine engine;
    const Bytes plainBulk = makeRandom(5000u, 404u);
    const Bytes smallExternal = makeRandom(100u, 405u);

    std::vector<ColumnInput> row;
    row.push_back({StorageStrategy::Plain, plainBulk, false});
    row.push_back({StorageStrategy::External, smallExternal, false});

    EncodedRow encoded = engine.encodeRow(row);
    // Do not use RowGuard here: delete explicitly after assertions.
    CHECK_EQ(encoded.status, EncodeStatus::ResidualOversized);
    CHECK(encoded.columns[0].kind == ColumnKind::InlineRaw);
    CHECK(encoded.columns[0].inlineBytes == plainBulk);
    CHECK(encoded.columns[1].kind == ColumnKind::External);
    CHECK_EQ(encoded.storedSize(), static_cast<std::uint64_t>(5018u));

    engine.deleteRow(encoded);
    CHECK_EQ(engine.toastTable().valueCount(), 0u);
}

void test_update_reuse_and_reference_cleanup() {
    // Explicit unchanged flag: the big EXTERNAL field reuses value_id and
    // gains a second reference; dropping the old row leaves the value alive.
    {
        ToastEngine engine;
        const Bytes big = makeRandom(8000u, 101u);
        const Bytes plainV1 = filledBytes(10u, 0x11u);

        std::vector<ColumnInput> v1;
        v1.push_back({StorageStrategy::External, big, false});
        v1.push_back({StorageStrategy::Plain, plainV1, false});
        EncodedRow r1 = engine.encodeRow(v1);

        const std::uint32_t valueId = r1.columns[0].pointer.valueId;
        CHECK_EQ(valueId, 1u);
        CHECK_EQ(engine.toastTable().refCount(valueId), 1);
        CHECK_EQ(engine.toastTable().insertCalls(), 1u);
        CHECK_EQ(engine.toastTable().chunksWritten(), 5u);  // 4*1996 + 16

        const Bytes plainV2 = filledBytes(10u, 0x22u);
        std::vector<ColumnInput> v2;
        v2.push_back({StorageStrategy::External, Bytes{}, true});  // unchanged
        v2.push_back({StorageStrategy::Plain, plainV2, false});
        EncodedRow r2 = engine.updateRow(r1, v2);

        CHECK(r2.columns[0].kind == ColumnKind::External);
        CHECK_EQ(r2.columns[0].pointer.valueId, valueId);
        CHECK_EQ(engine.toastTable().insertCalls(), 1u);
        CHECK_EQ(engine.toastTable().chunksWritten(), 5u);
        CHECK_EQ(engine.toastTable().refCount(valueId), 2);
        CHECK(engine.readColumn(r2.columns[0]) == big);
        CHECK(r2.columns[1].inlineBytes == plainV2);

        // Old row version dropped: its reference goes away, value survives.
        engine.deleteRow(r1);
        CHECK(r1.released);
        CHECK(engine.toastTable().contains(valueId));
        CHECK_EQ(engine.toastTable().refCount(valueId), 1);
        CHECK(engine.readSubstring(r2.columns[0], 7990u, 10u) ==
              substringOf(big, 7990u, 10u));

        // Update the big field to new content: a fresh value is written; the
        // old value stays alive because r2 still references it.
        const Bytes big2 = makeRandom(8000u, 202u);
        std::vector<ColumnInput> v3;
        v3.push_back({StorageStrategy::External, big2, false});
        v3.push_back({StorageStrategy::Plain, plainV2, false});
        EncodedRow r3 = engine.updateRow(r2, v3);

        const std::uint32_t valueId2 = r3.columns[0].pointer.valueId;
        CHECK(valueId2 != valueId);
        CHECK_EQ(valueId2, 2u);
        CHECK_EQ(engine.toastTable().insertCalls(), 2u);
        CHECK_EQ(engine.toastTable().refCount(valueId), 1);
        CHECK_EQ(engine.toastTable().refCount(valueId2), 1);
        CHECK(engine.toastTable().contains(valueId));
        CHECK(engine.readColumn(r3.columns[0]) == big2);

        // Dropping r2 removes the old big object and all of its chunks.
        engine.deleteRow(r2);
        CHECK(!engine.toastTable().contains(valueId));
        CHECK(!engine.toastTable().hasChunk(valueId, 0u));
        CHECK(!engine.toastTable().hasChunk(valueId, 4u));
        CHECK(engine.toastTable().contains(valueId2));

        // Dropping r3 removes the replacement object; store is empty.
        engine.deleteRow(r3);
        CHECK(!engine.toastTable().contains(valueId2));
        CHECK_EQ(engine.toastTable().valueCount(), 0u);
        CHECK_EQ(engine.toastTable().chunkRowCount(), 0u);
    }

    // Content-based change detection: identical new bytes reuse value_id
    // even without the explicit unchanged flag.
    {
        ToastEngine engine;
        const Bytes big = makeRandom(4000u, 303u);
        std::vector<ColumnInput> v1;
        v1.push_back({StorageStrategy::External, big, false});
        EncodedRow a = engine.encodeRow(v1);
        const std::uint32_t id = a.columns[0].pointer.valueId;

        std::vector<ColumnInput> v2;
        v2.push_back({StorageStrategy::External, big, false});
        EncodedRow b = engine.updateRow(a, v2, /*detectUnchanged=*/true);
        CHECK_EQ(b.columns[0].pointer.valueId, id);
        CHECK_EQ(engine.toastTable().insertCalls(), 1u);
        CHECK_EQ(engine.toastTable().refCount(id), 2);

        // Different content is not reused.
        const Bytes other = makeRandom(4000u, 304u);
        std::vector<ColumnInput> v3;
        v3.push_back({StorageStrategy::External, other, false});
        EncodedRow c = engine.updateRow(a, v3, /*detectUnchanged=*/true);
        CHECK(c.columns[0].pointer.valueId != id);
        CHECK_EQ(engine.toastTable().insertCalls(), 2u);

        engine.deleteRow(a);
        engine.deleteRow(b);
        engine.deleteRow(c);
        CHECK_EQ(engine.toastTable().valueCount(), 0u);
    }

    // deleteRow is idempotent and inline-only rows need no cleanup.
    {
        ToastEngine engine;
        std::vector<ColumnInput> externalRow;
        externalRow.push_back({StorageStrategy::External, makeRandom(2500u, 404u),
                               false});
        EncodedRow row = engine.encodeRow(externalRow);
        engine.deleteRow(row);
        engine.deleteRow(row);  // must be a no-op
        CHECK_EQ(engine.toastTable().valueCount(), 0u);

        std::vector<ColumnInput> inlineRow;
        inlineRow.push_back({StorageStrategy::Plain, filledBytes(50u, 0x77u), false});
        EncodedRow plain = engine.encodeRow(inlineRow);
        engine.deleteRow(plain);
        CHECK_EQ(engine.toastTable().valueCount(), 0u);
    }

    // RowGuard releases automatically at scope exit.
    {
        ToastEngine engine;
        {
            std::vector<ColumnInput> row;
            row.push_back({StorageStrategy::Extended, makeRandom(3000u, 505u),
                           false});
            EncodedRow guarded = engine.encodeRow(row);
            RowGuard guard(engine, guarded);
            CHECK_EQ(engine.toastTable().valueCount(), 1u);
        }
        CHECK_EQ(engine.toastTable().valueCount(), 0u);
        CHECK_EQ(engine.toastTable().chunkRowCount(), 0u);
    }
}

void test_row_image_codec_roundtrip() {
    ToastEngine engine;
    const Bytes plainPayload = makeRepeated(100u, kShortUnit);
    const Bytes compressedPayload = makeRepeated(5000u, kLongUnit);
    const Bytes externalPayload = makeRandom(6000u, 606u);

    std::vector<ColumnInput> row;
    row.push_back({StorageStrategy::Plain, plainPayload, false});
    row.push_back({StorageStrategy::Extended, compressedPayload, false});
    row.push_back({StorageStrategy::External, externalPayload, false});

    EncodedRow encoded = engine.encodeRow(row);

    Bytes image = serializeEncodedRow(encoded);
    CHECK(image.size() > ToastPointer::WIRE_SIZE);

    EncodedRow restored = deserializeEncodedRow(ByteView(image));
    CHECK_EQ(restored.columns.size(), encoded.columns.size());
    for (std::size_t i = 0; i < encoded.columns.size(); ++i) {
        CHECK(restored.columns[i].strategy == encoded.columns[i].strategy);
        CHECK(restored.columns[i].kind == encoded.columns[i].kind);
        if (encoded.columns[i].kind == ColumnKind::External) {
            CHECK(restored.columns[i].pointer == encoded.columns[i].pointer);
        } else {
            CHECK(restored.columns[i].inlineBytes == encoded.columns[i].inlineBytes);
        }
        // Pointers still resolve through the same TOAST table.
        CHECK(engine.readColumn(restored.columns[i]) ==
              engine.readColumn(encoded.columns[i]));
    }

    // Corrupt magic and truncation are rejected.
    Bytes badMagic = image;
    badMagic[0] ^= 0xFFu;
    CHECK_THROWS_CODE(deserializeEncodedRow(ByteView(badMagic)),
                      ErrorCode::CorruptData);
    Bytes truncated(image.begin(), image.begin() + 20);
    CHECK_THROWS_CODE(deserializeEncodedRow(ByteView(truncated)),
                      ErrorCode::CorruptData);

    engine.deleteRow(encoded);
}

void test_config_validation() {
    ToastConfig badChunk;
    badChunk.maxChunkSize = 0u;
    CHECK_THROWS_CODE(([&]() { ToastEngine engine(badChunk); }()),
                      ErrorCode::InvalidArgument);

    ToastConfig badGain;
    badGain.minCompressionGain = 1.5;
    CHECK_THROWS_CODE(([&]() { ToastEngine engine(badGain); }()),
                      ErrorCode::InvalidArgument);

    ToastConfig badThreshold;
    badThreshold.tupleThreshold = 0u;
    CHECK_THROWS_CODE(([&]() { ToastEngine engine(badThreshold); }()),
                      ErrorCode::InvalidArgument);
}

}  // namespace

int main() {
    std::printf("TOAST library test suite (C++17)\n");
    RUN_TEST(test_pglz_roundtrip_and_ratio);
    RUN_TEST(test_pointer_wire_format);
    RUN_TEST(test_chunk_splitting_and_range_reads);
    RUN_TEST(test_engine_substring_boundaries);
    RUN_TEST(test_no_trigger_keeps_everything_inline);
    RUN_TEST(test_four_strategy_mixed_schedule);
    RUN_TEST(test_greedy_descending_externalization_order);
    RUN_TEST(test_main_last_resort_and_gain_fallback);
    RUN_TEST(test_plain_never_offloaded_residual);
    RUN_TEST(test_update_reuse_and_reference_cleanup);
    RUN_TEST(test_row_image_codec_roundtrip);
    RUN_TEST(test_config_validation);

    std::printf("\n==== %d checks, %d failures ====\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
