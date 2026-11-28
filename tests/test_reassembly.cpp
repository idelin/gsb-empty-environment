#include "mptcp/reassembly.hpp"

#include "test_util.hpp"

#include <cstdint>
#include <vector>

namespace {

void test_in_order_and_duplicate() {
    mptcp::Reassembler reassembler(100U);
    mptcp::ReassemblyResult result =
        reassembler.insert(100U, test_util::bytes("abc"));
    CHECK(result.ok());
    CHECK_STR(test_util::text(result.data), "abc");
    CHECK_EQ(reassembler.next_dsn(), 103U);

    result = reassembler.insert(101U, test_util::bytes("bc"));
    CHECK(result.ok());
    CHECK(result.data.empty());
    CHECK(!result.inserted_new);
    CHECK_EQ(reassembler.next_dsn(), 103U);
}

void test_out_of_order_and_overlap_error() {
    mptcp::Reassembler reassembler;
    mptcp::ReassemblyResult result =
        reassembler.insert(4U, test_util::bytes("efgh"));
    CHECK(result.ok());
    CHECK(result.data.empty());
    CHECK_EQ(reassembler.buffered_bytes(), 4U);

    result = reassembler.insert(0U, test_util::bytes("abcd"));
    CHECK(result.ok());
    CHECK_STR(test_util::text(result.data), "abcdefgh");
    CHECK_EQ(reassembler.next_dsn(), 8U);

    result = reassembler.insert(2U, test_util::bytes("ZZ"));
    CHECK(result.status == mptcp::ReassemblyStatus::InconsistentOverlap);
    CHECK_EQ(result.conflict_dsn, 2U);

    result = reassembler.insert(2U, test_util::bytes("cd"));
    CHECK(result.ok());
    CHECK(result.data.empty());
}

void test_fin_virtual_byte_is_ordered() {
    mptcp::Reassembler reassembler;
    mptcp::ReassemblyResult result = reassembler.insert_fin(6U);
    CHECK(result.ok());
    CHECK(!result.data_fin);
    CHECK(!reassembler.closed());

    result = reassembler.insert(3U, test_util::bytes("def"));
    CHECK(result.ok());
    CHECK(result.data.empty());
    CHECK(!reassembler.closed());

    result = reassembler.insert(0U, test_util::bytes("abc"));
    CHECK(result.ok());
    CHECK_STR(test_util::text(result.data), "abcdef");
    CHECK(result.data_fin);
    CHECK(result.connection_closed);
    CHECK(reassembler.closed());
    CHECK_EQ(reassembler.next_dsn(), 7U);

    result = reassembler.insert_fin(6U);
    CHECK(result.ok());
    CHECK(!result.data_fin);
    CHECK(reassembler.closed());

    result = reassembler.insert(6U, test_util::bytes("x"));
    CHECK(result.status == mptcp::ReassemblyStatus::DataAfterFin);
}

void test_fin_conflicts() {
    mptcp::Reassembler reassembler;
    CHECK(reassembler.insert_fin(4U).ok());
    mptcp::ReassemblyResult result = reassembler.insert_fin(5U);
    CHECK(result.status == mptcp::ReassemblyStatus::ConflictingFin);

    mptcp::Reassembler other;
    CHECK(other.insert(0U, test_util::bytes("abcdef")).ok());
    result = other.insert_fin(3U);
    CHECK(result.status == mptcp::ReassemblyStatus::DataOverlapsFin);

    mptcp::Reassembler future;
    CHECK(future.insert(10U, test_util::bytes("future")).ok());
    result = future.insert_fin(5U);
    CHECK(result.status == mptcp::ReassemblyStatus::DataAfterFin);
}

void test_fin_attached_to_data() {
    mptcp::Reassembler reassembler;
    mptcp::ReassemblyResult result =
        reassembler.insert(0U, test_util::bytes("abc"), true);
    CHECK(result.ok());
    CHECK_STR(test_util::text(result.data), "abc");
    CHECK(result.data_fin);
    CHECK_EQ(result.data.size(), 3U);
    CHECK_EQ(reassembler.next_dsn(), 4U);
    CHECK_EQ(reassembler.fin_dsn().value_or(999U), 3U);
}

void test_known_ranges_and_initial_dsn() {
    const std::uint64_t initial = 0xFFFFFFFFFFFFFFFEULL;
    mptcp::Reassembler reassembler(initial);
    mptcp::ReassemblyResult result =
        reassembler.insert(initial, test_util::bytes("xy"));
    CHECK(result.ok());
    CHECK_STR(test_util::text(result.data), "xy");
    CHECK_EQ(reassembler.next_dsn(), 0U);

    result = reassembler.insert(0U, test_util::bytes("z"), true);
    CHECK(result.ok());
    CHECK_STR(test_util::text(result.data), "z");
    CHECK(reassembler.closed());
    const auto ranges = reassembler.known_ranges();
    CHECK_EQ(ranges.size(), 2U);
}

}  // namespace

int main() {
    test_in_order_and_duplicate();
    test_out_of_order_and_overlap_error();
    test_fin_virtual_byte_is_ordered();
    test_fin_conflicts();
    test_fin_attached_to_data();
    test_known_ranges_and_initial_dsn();
    return test_util::finish("test_reassembly");
}
