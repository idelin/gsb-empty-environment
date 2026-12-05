#include "test_framework.hpp"

#include "mioty/reassembly.hpp"
#include "mioty/common.hpp"

using namespace mioty;

namespace {

const Eui64 kEui = euiFromHex("0200000000000001");
const std::uint16_t kTelegram = 0x0100;

Fragment makeFragment(std::uint8_t total, std::uint8_t index, const std::string& data,
                      std::uint16_t telegramId = kTelegram) {
    Fragment fragment;
    fragment.telegramId = telegramId;
    fragment.total = total;
    fragment.index = index;
    fragment.data.assign(data.begin(), data.end());
    return fragment;
}

} // namespace

MIOTY_TEST_CASE(reassembly_in_order_three_fragments) {
    ReassemblyEngine engine(5000);
    ReasmResult r0 = engine.addFragment(kEui, makeFragment(3, 0, "AAA"), 0);
    MIOTY_CHECK(r0.status == ReasmStatus::Accepted);
    MIOTY_CHECK(engine.groupCount() == 1);
    ReasmResult r1 = engine.addFragment(kEui, makeFragment(3, 1, "BBB"), 10);
    MIOTY_CHECK(r1.status == ReasmStatus::Accepted);
    ReasmResult r2 = engine.addFragment(kEui, makeFragment(3, 2, "CCC"), 20);
    MIOTY_CHECK(r2.status == ReasmStatus::Complete);
    MIOTY_CHECK(r2.message.has_value());
    MIOTY_CHECK_BYTES_EQ(r2.message->data, 'A', 'A', 'A', 'B', 'B', 'B', 'C', 'C', 'C');
    MIOTY_CHECK(r2.message->fragmentCount == 3);
    MIOTY_CHECK(r2.message->telegramId == kTelegram);
}

MIOTY_TEST_CASE(reassembly_out_of_order) {
    ReassemblyEngine engine(5000);
    engine.addFragment(kEui, makeFragment(4, 2, "CC"), 0);
    engine.addFragment(kEui, makeFragment(4, 0, "AA"), 1);
    MIOTY_CHECK(engine.pendingFragmentCount(kEui, kTelegram) == 2);
    engine.addFragment(kEui, makeFragment(4, 3, "DD"), 2);
    ReasmResult done = engine.addFragment(kEui, makeFragment(4, 1, "BB"), 3);
    MIOTY_CHECK(done.status == ReasmStatus::Complete);
    MIOTY_CHECK_BYTES_EQ(done.message->data, 'A', 'A', 'B', 'B', 'C', 'C', 'D', 'D');
}

MIOTY_TEST_CASE(reassembly_single_fragment_completes_immediately) {
    ReassemblyEngine engine(5000);
    ReasmResult result = engine.addFragment(kEui, makeFragment(1, 0, "SOLO"), 0);
    MIOTY_CHECK(result.status == ReasmStatus::Complete);
    MIOTY_CHECK_BYTES_EQ(result.message->data, 'S', 'O', 'L', 'O');
}

MIOTY_TEST_CASE(reassembly_duplicate_identical_is_deduped) {
    ReassemblyEngine engine(5000);
    const Fragment first = makeFragment(3, 0, "AAA");
    MIOTY_CHECK(engine.addFragment(kEui, first, 0).status == ReasmStatus::Accepted);
    ReasmResult dup = engine.addFragment(kEui, first, 10);
    MIOTY_CHECK(dup.status == ReasmStatus::Duplicate);
    MIOTY_CHECK(engine.pendingFragmentCount(kEui, kTelegram) == 1);

    engine.addFragment(kEui, makeFragment(3, 1, "BBB"), 20);
    ReasmResult done = engine.addFragment(kEui, makeFragment(3, 2, "CCC"), 30);
    MIOTY_CHECK(done.status == ReasmStatus::Complete);
    MIOTY_CHECK_BYTES_EQ(done.message->data, 'A', 'A', 'A', 'B', 'B', 'B', 'C', 'C', 'C');

    // A replica arriving after completion is still recognized as duplicate.
    ReasmResult after = engine.addFragment(kEui, first, 40);
    MIOTY_CHECK(after.status == ReasmStatus::Duplicate);
}

MIOTY_TEST_CASE(reassembly_duplicate_conflict_rejected_without_corruption) {
    ReassemblyEngine engine(5000);
    engine.addFragment(kEui, makeFragment(2, 0, "ORIGINAL"), 0);
    ReasmResult conflict = engine.addFragment(kEui, makeFragment(2, 0, "TAMPERED"), 1);
    MIOTY_CHECK(conflict.status == ReasmStatus::DuplicateConflict);

    ReasmResult done = engine.addFragment(kEui, makeFragment(2, 1, "SECOND"), 2);
    MIOTY_CHECK(done.status == ReasmStatus::Complete);
    MIOTY_CHECK_BYTES_EQ(done.message->data,
                         'O', 'R', 'I', 'G', 'I', 'N', 'A', 'L', 'S', 'E', 'C', 'O', 'N', 'D');
}

MIOTY_TEST_CASE(reassembly_out_of_range_indices_rejected) {
    ReassemblyEngine engine(5000);

    Fragment indexEqualsTotal = makeFragment(3, 3, "X");
    MIOTY_CHECK(engine.addFragment(kEui, indexEqualsTotal, 0).status ==
               ReasmStatus::OutOfRange);

    Fragment zeroTotal = makeFragment(0, 0, "X");
    MIOTY_CHECK(engine.addFragment(kEui, zeroTotal, 0).status ==
               ReasmStatus::OutOfRange);

    Fragment tooMany = makeFragment(MAX_FRAGMENTS + 1, 0, "X");
    MIOTY_CHECK(engine.addFragment(kEui, tooMany, 0).status == ReasmStatus::OutOfRange);

    Fragment hugeIndex = makeFragment(3, 200, "X");
    MIOTY_CHECK(engine.addFragment(kEui, hugeIndex, 0).status == ReasmStatus::OutOfRange);

    MIOTY_CHECK(engine.groupCount() == 0);
}

MIOTY_TEST_CASE(reassembly_timeout_discards_half_packet) {
    ReassemblyEngine engine(1000);

    // Old assembly attempt: fragments 0 and 1 of 3.
    MIOTY_CHECK(engine.addFragment(kEui, makeFragment(3, 0, "OLD0"), 0).status ==
               ReasmStatus::Accepted);
    MIOTY_CHECK(engine.addFragment(kEui, makeFragment(3, 1, "OLD1"), 100).status ==
               ReasmStatus::Accepted);
    MIOTY_CHECK(engine.groupCount() == 1);

    // Explicit purge at the assembly-window boundary (deadline = 0 + 1000).
    MIOTY_CHECK(engine.purgeExpired(999) == 0);
    MIOTY_CHECK(engine.purgeExpired(1000) == 1);
    MIOTY_CHECK(engine.groupCount() == 0);

    // Fresh telegram after timeout completes with only NEW payloads.
    MIOTY_CHECK(engine.addFragment(kEui, makeFragment(3, 0, "NEW0"), 2000).status ==
               ReasmStatus::Accepted);
    MIOTY_CHECK(engine.addFragment(kEui, makeFragment(3, 1, "NEW1"), 2010).status ==
               ReasmStatus::Accepted);
    ReasmResult done = engine.addFragment(kEui, makeFragment(3, 2, "NEW2"), 2020);
    MIOTY_CHECK(done.status == ReasmStatus::Complete);
    MIOTY_CHECK_BYTES_EQ(done.message->data,
                         'N', 'E', 'W', '0', 'N', 'E', 'W', '1', 'N', 'E', 'W', '2');
    const std::string assembled(reinterpret_cast<const char*>(done.message->data.data()),
                               done.message->data.size());
    MIOTY_CHECK(assembled.find("OLD") == std::string::npos);
}

MIOTY_TEST_CASE(reassembly_late_fragment_after_timeout_restarts_group) {
    ReassemblyEngine engine(1000);
    engine.addFragment(kEui, makeFragment(3, 0, "OLD0"), 0);
    engine.addFragment(kEui, makeFragment(3, 1, "OLD1"), 100);

    // A late fragment at t=2000 crosses the deadline: the old group is dropped
    // and this fragment starts a new assembly attempt.
    ReasmResult late = engine.addFragment(kEui, makeFragment(3, 0, "NEW0"), 2000);
    MIOTY_CHECK(late.status == ReasmStatus::ExpiredRestarted);
    MIOTY_CHECK(engine.pendingFragmentCount(kEui, kTelegram) == 1);

    engine.addFragment(kEui, makeFragment(3, 1, "NEW1"), 2010);
    ReasmResult done = engine.addFragment(kEui, makeFragment(3, 2, "NEW2"), 2020);
    MIOTY_CHECK(done.status == ReasmStatus::Complete);
    MIOTY_CHECK_BYTES_EQ(done.message->data,
                         'N', 'E', 'W', '0', 'N', 'E', 'W', '1', 'N', 'E', 'W', '2');
}

MIOTY_TEST_CASE(reassembly_groups_isolated_by_eui_and_telegram_id) {
    ReassemblyEngine engine(5000);
    const Eui64 otherEui = euiFromHex("0200000000000002");

    engine.addFragment(kEui, makeFragment(2, 0, "A0", 0x0001), 0);
    engine.addFragment(kEui, makeFragment(2, 0, "B0", 0x0002), 0);
    engine.addFragment(otherEui, makeFragment(2, 0, "C0", 0x0001), 0);
    MIOTY_CHECK(engine.groupCount() == 3);

    engine.clearEui(kEui);
    MIOTY_CHECK(engine.groupCount() == 1);
    MIOTY_CHECK(engine.pendingFragmentCount(otherEui, 0x0001) == 1);
    MIOTY_CHECK(engine.pendingFragmentCount(kEui, 0x0001) == 0);
}

MIOTY_TEST_CASE(reassembly_max_64_fragments_reverse_order) {
    ReassemblyEngine engine(5000);
    const std::uint16_t telegramId = 0x0F0F;

    // Deliver all 64 fragments in reverse order; index 63 exercises bit 63.
    for (int i = MAX_FRAGMENTS - 1; i >= 0; --i) {
        Fragment fragment = makeFragment(MAX_FRAGMENTS, static_cast<std::uint8_t>(i),
                                          std::string(1, static_cast<char>(i & 0x7F)),
                                          telegramId);
        ReasmResult result = engine.addFragment(kEui, fragment, i);
        if (i > 0) {
            MIOTY_CHECK(result.status == ReasmStatus::Accepted);
        } else {
            MIOTY_CHECK(result.status == ReasmStatus::Complete);
            MIOTY_CHECK(result.message.has_value());
            MIOTY_CHECK_EQ(result.message->data.size(), static_cast<std::size_t>(64));
            for (int j = 0; j < 64; ++j) {
                MIOTY_CHECK_EQ(result.message->data[j],
                                static_cast<std::uint8_t>(j & 0x7F));
            }
        }
    }
}
