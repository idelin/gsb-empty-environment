#include <numeric>

#include "someipsec/tp_reassembly.hpp"
#include "test_builders.hpp"
#include "test_framework.hpp"

using namespace someipsec;
using namespace someipsec_test;

namespace {

TpHeader tp(std::uint32_t offset, bool more) {
    return TpHeader{offset, 0U, more};
}

std::vector<Byte> payload(std::size_t size, Byte seed = 0U) {
    std::vector<Byte> data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<Byte>(seed + i);
    }
    return data;
}

}  // namespace

TEST_CASE(tp_reassembles_three_aligned_fragments) {
    TpReassembler reassembler;

    auto first = payload(16U, 0U);
    auto second = payload(16U, 32U);
    auto third = payload(8U, 64U);

    auto r1 = reassembler.addSegment(tp(0U, true), first.data(), first.size());
    REQUIRE(r1.ok());
    REQUIRE(r1.value().empty());
    auto r2 = reassembler.addSegment(tp(16U, true), second.data(),
                                     second.size());
    REQUIRE(r2.ok());
    auto r3 = reassembler.addSegment(tp(32U, false), third.data(),
                                     third.size());
    REQUIRE(r3.ok());
    REQUIRE(reassembler.completed());
    REQUIRE(r3.value().size() == 40U);
    REQUIRE(r3.value()[0] == 0U);
    REQUIRE(r3.value()[39] == static_cast<Byte>(64U + 7U));
}

TEST_CASE(tp_reassembler_rejects_unaligned_offset_directly) {
    TpReassembler reassembler;
    auto initial = payload(16U);
    REQUIRE(reassembler.addSegment(tp(0U, true), initial.data(),
                                   initial.size())
                .ok());

    auto data = payload(16U);
    TpHeader unaligned{8U, 0U, true};  // Not a multiple of 16.
    REQUIRE_ERROR(
        reassembler.addSegment(unaligned, data.data(), data.size()),
        SecError::TpOffsetUnaligned);
}

TEST_CASE(tp_reassembles_out_of_order_segments) {
    TpReassembler reassembler;
    auto first = payload(16U, 0U);
    auto middle = payload(16U, 16U);
    auto last = payload(4U, 32U);

    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    REQUIRE(reassembler.addSegment(tp(32U, false), last.data(), last.size())
                .ok());
    REQUIRE(!reassembler.completed());
    auto completed =
        reassembler.addSegment(tp(16U, true), middle.data(), middle.size());
    REQUIRE(completed.ok());
    REQUIRE(reassembler.completed());
    REQUIRE(completed.value().size() == 36U);
}

TEST_CASE(tp_rejects_overlapping_offsets) {
    TpReassembler reassembler;
    auto first = payload(16U);
    auto overlap = payload(16U);
    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    // With 16-byte aligned offsets, a retransmitted segment is the canonical
    // overlap attack and must be rejected rather than silently overwritten.
    REQUIRE_ERROR(
        reassembler.addSegment(tp(0U, true), overlap.data(), overlap.size()),
        SecError::TpOverlap);

    // A forged unaligned segment would partially overlap covered bytes; it
    // is stopped at the alignment boundary first.
    TpHeader forged{8U, 0U, true};
    REQUIRE_ERROR(
        reassembler.addSegment(forged, overlap.data(), overlap.size()),
        SecError::TpOffsetUnaligned);
}

TEST_CASE(tp_rejects_duplicate_segment) {
    TpReassembler reassembler;
    auto first = payload(16U);
    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    REQUIRE_ERROR(
        reassembler.addSegment(tp(0U, true), first.data(), first.size()),
        SecError::TpOverlap);
}

TEST_CASE(tp_rejects_nonzero_reserved_bits) {
    TpReassemblyManager manager;
    SomeIpHeader header = makeHeader(
        1U, 1U, 9U, 1U, SomeIpMessageType::TpRequest);
    std::vector<Byte> datagram(36U, 0U);
    std::vector<Byte> body(20U, 0U);
    writeU32(body.data(), 0x00000006U);  // Reserved bits set.
    auto full = buildSomeIp(header, body);
    datagram = full;
    REQUIRE_ERROR(
        manager.process(datagram.data(), datagram.size()),
        SecError::BadTpHeader);
}

TEST_CASE(tp_rejects_append_after_final_segment) {
    TpReassembler reassembler;
    auto first = payload(16U);
    auto finalSegment = payload(8U, 16U);
    auto smuggled = payload(8U, 24U);
    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    REQUIRE(reassembler
                .addSegment(tp(16U, false), finalSegment.data(),
                            finalSegment.size())
                .ok());
    REQUIRE(reassembler.completed());
    REQUIRE_ERROR(
        reassembler.addSegment(tp(24U, false), smuggled.data(),
                               smuggled.size()),
        SecError::TpAfterLast);
}

TEST_CASE(tp_rejects_first_segment_with_nonzero_offset) {
    TpReassembler reassembler;
    auto data = payload(16U);
    REQUIRE_ERROR(
        reassembler.addSegment(tp(16U, true), data.data(), data.size()),
        SecError::TpBadFirstOffset);
}

TEST_CASE(tp_final_segment_with_missing_gap_stays_incomplete) {
    TpReassembler reassembler;
    auto first = payload(16U, 0U);
    // Skip bytes 16..31 and declare the final segment at offset 32.
    auto last = payload(8U, 32U);

    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    auto result =
        reassembler.addSegment(tp(32U, false), last.data(), last.size());
    REQUIRE(result.ok());
    REQUIRE(result.value().empty());
    REQUIRE(!reassembler.completed());

    // Filling the gap now closes the stream.
    auto middle = payload(16U, 16U);
    auto completed =
        reassembler.addSegment(tp(16U, true), middle.data(), middle.size());
    REQUIRE(completed.ok());
    REQUIRE(reassembler.completed());
    REQUIRE(completed.value().size() == 40U);
}

TEST_CASE(tp_rejects_integer_overflow) {
    TpReassembler reassembler;
    auto initial = payload(16U);
    REQUIRE(reassembler.addSegment(tp(0U, true), initial.data(),
                                   initial.size())
                .ok());
    auto huge = payload(16U);
    // Offset 0xFFFFFFF0 plus 16 bytes wraps past UINT32_MAX.
    REQUIRE_ERROR(
        reassembler.addSegment(tp(0xFFFFFFF0U, true), huge.data(),
                               huge.size()),
        SecError::TpOverflow);
}

TEST_CASE(tp_enforces_fragment_count_budget) {
    TpLimits limits;
    limits.maxFragments = 2U;
    TpReassembler reassembler(limits);
    auto first = payload(16U, 0U);
    auto second = payload(16U, 16U);
    auto third = payload(8U, 32U);
    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    REQUIRE(reassembler.addSegment(tp(16U, true), second.data(),
                                   second.size())
                .ok());
    REQUIRE_ERROR(
        reassembler.addSegment(tp(32U, false), third.data(), third.size()),
        SecError::TpBudgetExceeded);
}

TEST_CASE(tp_enforces_total_byte_budget) {
    TpLimits limits;
    limits.maxReassembledBytes = 24U;
    TpReassembler reassembler(limits);
    auto first = payload(16U);
    auto oversized = payload(16U, 16U);
    REQUIRE(reassembler.addSegment(tp(0U, true), first.data(), first.size())
                .ok());
    REQUIRE_ERROR(
        reassembler.addSegment(tp(16U, true), oversized.data(),
                               oversized.size()),
        SecError::TpBudgetExceeded);
}

TEST_CASE(tp_manager_rebuilds_complete_datagram) {
    TpReassemblyManager manager;
    SomeIpHeader header = makeHeader(
        0x1000U, 0x0002U, 0x0007U, 0x0005U,
        SomeIpMessageType::TpResponse);
    std::vector<Byte> fullPayload(40U);
    std::iota(fullPayload.begin(), fullPayload.end(), Byte{1});
    const std::vector<Byte> complete = buildSomeIp(header, fullPayload);
    const auto fragments = splitIntoTp(complete, 16U);
    REQUIRE(fragments.size() == 3U);

    auto p1 = manager.process(fragments[0].data(), fragments[0].size());
    REQUIRE(p1.ok());
    REQUIRE(p1.value().pending);
    auto p2 = manager.process(fragments[1].data(), fragments[1].size());
    REQUIRE(p2.ok());
    REQUIRE(p2.value().pending);
    auto p3 = manager.process(fragments[2].data(), fragments[2].size());
    REQUIRE(p3.ok());
    REQUIRE(!p3.value().pending);
    // Reassembly strips the TP flag from Message Type (0xA0 -> 0x80) and
    // rewrites Length for the non-TP representation.
    SomeIpHeader expectedHeader = header;
    expectedHeader.messageType = SomeIpMessageType::Response;
    const std::vector<Byte> expected = buildSomeIp(expectedHeader, fullPayload);
    REQUIRE(p3.value().datagram == expected);
    REQUIRE(manager.openStreamCount() == 0U);
}

int main() {
    return runAll("tp");
}
