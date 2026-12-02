#include "spdmv_test.hpp"

#include <array>
#include <cstring>

#include "spdmv/spdmv.hpp"

using namespace spdmv;

static Bytes asciiBytes(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

SPDMV_TEST(transcript_raw_concatenation_known_answer) {
    Bytes chunkA(16);
    for (int i = 0; i < 16; ++i) chunkA[i] = static_cast<uint8_t>(i);
    Bytes chunkB = asciiBytes("SPDM-VCA");

    Transcript tr(builtinHashApi(), HashAlgo::Sha256);
    tr.append(TranscriptStream::Vca, chunkA);
    tr.append(TranscriptStream::Vca, chunkB);

    Bytes digest = tr.digest(TranscriptStream::Vca);
    CHECK_EQ(toHex(digest),
             std::string("a95dd432ff658baa1ad19809ef720cf7b4c606ed1e319dbb4e2c707e806d8869"));
    CHECK_EQ(tr.chunkCount(TranscriptStream::Vca), 2u);
    CHECK_EQ(tr.byteSize(TranscriptStream::Vca), 24u);
}

SPDMV_TEST(th_context_prefix_layout_and_known_answer) {
    Bytes prefix;
    CHECK_STATUS_OK(makeThContextPrefix(HashAlgo::Sha256, SPDM_VER_1_2,
                                       TH_STAGE_1, defaultTh1Label(), prefix));
    CHECK_EQ(prefix.size(), TH_CONTEXT_PREFIX_SIZE);
    // Exact frame head (magic/version/stage/hash-id + 29-byte label =
    // 37 bytes); the remaining 27 bytes are deterministic NUL padding.
    const std::string prefixHeadHex =
        "5350444d01120100445350303237342d56312e322d4b45592d45584348414e47452d"
        "544831";
    std::string expectedPrefixHex = prefixHeadHex + std::string(54, '0');
    CHECK_EQ(toHex(prefix), expectedPrefixHex);
    CHECK_EQ(prefix[0], 'S');
    CHECK_EQ(prefix[4], TH_CONTEXT_FRAME_VERSION);
    CHECK_EQ(prefix[5], SPDM_VER_1_2);
    CHECK_EQ(prefix[6], TH_STAGE_1);
    CHECK_EQ(prefix[7], 0);  // SHA-256 algorithm id
    CHECK_EQ(prefix[37], 0);  // first padding byte

    Bytes chunkA(16);
    for (int i = 0; i < 16; ++i) chunkA[i] = static_cast<uint8_t>(i);
    Bytes chunkB = asciiBytes("SPDM-VCA");
    Transcript tr(builtinHashApi(), HashAlgo::Sha256);
    tr.append(TranscriptStream::Th1, chunkA);
    tr.append(TranscriptStream::Th1, chunkB);

    Bytes th1;
    CHECK_STATUS_OK(tr.thDigest(SPDM_VER_1_2, TH_STAGE_1, th1));
    CHECK_EQ(th1.size(), 32u);
    CHECK_EQ(toHex(th1),
             std::string("e4866db04071e2e4876463dccf892caec6fe56ac9372340c4944447f060b2496"));

    // SHA-384 / TH2 framing anchor.
    Transcript tr384(builtinHashApi(), HashAlgo::Sha384);
    tr384.append(TranscriptStream::Th2, chunkA);
    tr384.append(TranscriptStream::Th2, chunkB);
    Bytes th2;
    CHECK_STATUS_OK(tr384.thDigest(SPDM_VER_1_2, TH_STAGE_2, th2));
    CHECK_EQ(th2.size(), 48u);
    CHECK_EQ(toHex(th2),
             std::string("678d259731678c198d4c8ec4b4ffbed5e6391ffdd11c1dff1f8d28d23239672"
                         "7815700e38fb0be7deb61c36f43e47ffa"));
}

SPDMV_TEST(th_context_label_length_limit) {
    Bytes prefix;
    std::string tooLong(57, 'x');
    CHECK_ERROR_CODE(makeThContextPrefix(HashAlgo::Sha256, SPDM_VER_1_2,
                                        TH_STAGE_1, tooLong, prefix),
                     ContextTooLong);
    std::string exactly(56, 'y');
    CHECK_STATUS_OK(makeThContextPrefix(HashAlgo::Sha384, SPDM_VER_1_2,
                                        TH_STAGE_2, exactly, prefix));
    CHECK_EQ(prefix.size(), 64u);
    CHECK_EQ(prefix[8], 'y');
    CHECK_EQ(prefix[63], 'y');
}

namespace {
int g_countingUpdateCalls = 0;
void countingUpdateTrampoline(void* ctx, const uint8_t* data, size_t len) {
    ++g_countingUpdateCalls;
    builtinHashApi().update(ctx, data, len);
}
}  // namespace

SPDMV_TEST(transcript_uses_injected_incremental_callbacks) {
    HashApi counting = builtinHashApi();
    counting.update = countingUpdateTrampoline;

    g_countingUpdateCalls = 0;
    Transcript tr(counting, HashAlgo::Sha256);
    tr.append(TranscriptStream::L1, asciiBytes("request-bytes"));
    tr.append(TranscriptStream::L1, asciiBytes("response-body"));
    Bytes digest = tr.digest(TranscriptStream::L1);
    CHECK_EQ(digest.size(), 32u);
    CHECK_EQ(g_countingUpdateCalls, 2);  // one update per chunk

    g_countingUpdateCalls = 0;
    Bytes th;
    CHECK_STATUS_OK(tr.thDigest(SPDM_VER_1_2, TH_STAGE_1, th,
                                "test-label"));
    // Prefix update + the two L1? No: thDigest uses the Th1 stream which is
    // empty here; expect exactly one prefix update.
    CHECK_EQ(g_countingUpdateCalls, 1);
}

SPDMV_TEST(transcript_streams_are_independent) {
    Transcript tr(builtinHashApi(), HashAlgo::Sha256);
    tr.append(TranscriptStream::Vca, asciiBytes("vca"));
    tr.append(TranscriptStream::L1, asciiBytes("l1"));
    tr.append(TranscriptStream::L2, asciiBytes("l2"));
    tr.append(TranscriptStream::M1, asciiBytes("m1"));
    tr.append(TranscriptStream::M2, asciiBytes("m2"));
    tr.append(TranscriptStream::Th1, asciiBytes("th1"));
    tr.append(TranscriptStream::Th2, asciiBytes("th2"));

    // Each stream has exactly its own chunk; digests differ.
    Bytes dVca = tr.digest(TranscriptStream::Vca);
    Bytes dL1 = tr.digest(TranscriptStream::L1);
    Bytes dL2 = tr.digest(TranscriptStream::L2);
    Bytes dM1 = tr.digest(TranscriptStream::M1);
    Bytes dM2 = tr.digest(TranscriptStream::M2);
    Bytes dTh1 = tr.digest(TranscriptStream::Th1);
    Bytes dTh2 = tr.digest(TranscriptStream::Th2);
    CHECK_FALSE(constantTimeEqual(dVca.data(), dL1.data(), 32));
    CHECK_FALSE(constantTimeEqual(dL1.data(), dL2.data(), 32));
    CHECK_FALSE(constantTimeEqual(dM1.data(), dM2.data(), 32));
    CHECK_FALSE(constantTimeEqual(dTh1.data(), dTh2.data(), 32));
    CHECK_EQ(tr.byteSize(TranscriptStream::Vca), 3u);
    tr.clear();
    CHECK_EQ(tr.chunkCount(TranscriptStream::Vca), 0u);
}

SPDMV_TEST(transcript_order_sensitivity) {
    // Same byte set in different order must yield different digests -- this
    // is what makes exact message ordering (and no reordering) enforceable.
    Transcript a(builtinHashApi(), HashAlgo::Sha256);
    Transcript b(builtinHashApi(), HashAlgo::Sha256);
    a.append(TranscriptStream::Th1, asciiBytes("AAA"));
    a.append(TranscriptStream::Th1, asciiBytes("BBB"));
    b.append(TranscriptStream::Th1, asciiBytes("BBB"));
    b.append(TranscriptStream::Th1, asciiBytes("AAA"));
    Bytes da = a.digest(TranscriptStream::Th1);
    Bytes db = b.digest(TranscriptStream::Th1);
    CHECK_FALSE(constantTimeEqual(da.data(), db.data(), 32));
}
