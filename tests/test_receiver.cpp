#include "mptcp/dss.hpp"
#include "mptcp/receiver.hpp"

#include "test_util.hpp"

#include <cstdint>
#include <vector>

namespace {

mptcp::DssOption mapping_option(std::uint64_t dsn,
                                std::uint32_t ssn,
                                std::uint16_t length,
                                bool data_fin = false) {
    mptcp::DssMapping mapping{};
    mapping.dsn = dsn;
    mapping.ssn = ssn;
    mapping.data_level_length = length;
    mapping.data_fin = data_fin;
    return mptcp::make_dss_mapping(mapping);
}

void test_cross_subflow_out_of_order() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    const std::vector<std::uint8_t> payload = test_util::bytes("def");
    mptcp::ReceiveResult result = receiver.on_packet(
        2U, 5000U, payload, {mapping_option(3U, 5000U, 3U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK(result.data.empty());
    CHECK_EQ(receiver.data_ack(), 0U);

    result = receiver.on_packet(
        1U, 1000U, test_util::bytes("abc"), {mapping_option(0U, 1000U, 3U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "abcdef");
    CHECK_EQ(result.data_ack, 6U);
    CHECK_EQ(receiver.data_ack(), 6U);
}

void test_one_segment_spans_two_mappings() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));

    const std::vector<std::uint8_t> payload = test_util::bytes("abcdefgh");
    const std::vector<mptcp::DssOption> options{
        mapping_option(0U, 1000U, 4U),
        mapping_option(4U, 1004U, 4U)};

    const mptcp::ReceiveResult result =
        receiver.on_packet(1U, 1000U, payload, options);
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "abcdefgh");
    CHECK_EQ(result.data_ack, 8U);
}

void test_segment_spans_consistent_overlapping_mappings() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));

    CHECK(receiver
              .on_packet(1U,
                         1000U,
                         test_util::bytes("abcd"),
                         {mapping_option(0U, 1000U, 4U)})
              .ok());

    const std::vector<std::uint8_t> payload = test_util::bytes("cdefgh");
    const std::vector<mptcp::DssOption> options{
        mapping_option(2U, 1002U, 2U),
        mapping_option(4U, 1004U, 4U)};
    const mptcp::ReceiveResult result =
        receiver.on_packet(1U, 1002U, payload, options);
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "efgh");
    CHECK_EQ(result.data_ack, 8U);
}

void test_one_mapping_spans_multiple_packets() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));

    mptcp::ReceiveResult result = receiver.on_packet(
        1U, 100U, test_util::bytes("abcd"), {mapping_option(0U, 100U, 8U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "abcd");
    CHECK_EQ(result.data_ack, 4U);

    result = receiver.on_packet(
        1U, 104U, test_util::bytes("efgh"), {});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "efgh");
    CHECK_EQ(result.data_ack, 8U);
}

void test_reinjection_overlap_is_deduplicated() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    mptcp::ReceiveResult result = receiver.on_packet(
        1U, 0U, test_util::bytes("abcd"), {mapping_option(0U, 0U, 4U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "abcd");
    CHECK_EQ(result.data_ack, 4U);

    result = receiver.on_packet(
        2U, 0U, test_util::bytes("cdef"), {mapping_option(2U, 0U, 4U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "ef");
    CHECK_EQ(result.data_ack, 6U);
}

void test_inconsistent_reinjection_is_rejected() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    CHECK(receiver
              .on_packet(1U,
                         0U,
                         test_util::bytes("abcd"),
                         {mapping_option(0U, 0U, 4U)})
              .ok());

    const mptcp::ReceiveResult result =
        receiver.on_packet(2U,
                           0U,
                           test_util::bytes("ZZZ"),
                           {mapping_option(1U, 0U, 3U)});
    CHECK(result.status ==
          mptcp::ReceiveStatus::ReassemblyInconsistentOverlap);
    CHECK_EQ(receiver.data_ack(), 4U);
}

void test_data_fin_waits_for_all_dsn() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    mptcp::ReceiveResult result = receiver.on_packet(
        2U, 50U, mptcp::ByteView{}, {mapping_option(6U, 50U, 1U, true)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK(!receiver.fin_delivered());
    CHECK(!receiver.connection_closed());

    result = receiver.on_packet(
        1U, 10U, test_util::bytes("def"), {mapping_option(3U, 10U, 3U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK(result.data.empty());
    CHECK(!receiver.fin_delivered());

    result = receiver.on_packet(
        1U, 13U, test_util::bytes("abc"), {mapping_option(0U, 13U, 3U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "abcdef");
    CHECK(result.data_fin);
    CHECK(result.connection_closed);
    CHECK(receiver.connection_closed());
    CHECK_EQ(result.data_ack, 7U);

    result = receiver.on_packet(
        1U, 16U, test_util::bytes("x"), {mapping_option(6U, 16U, 1U)});
    CHECK(result.status == mptcp::ReceiveStatus::ConnectionClosed);
}

void test_data_fin_attached_to_last_payload() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));

    const mptcp::ReceiveResult result = receiver.on_packet(
        1U, 0U, test_util::bytes("abc"), {mapping_option(0U, 0U, 4U, true)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "abc");
    CHECK(result.data_fin);
    CHECK(result.connection_closed);
    CHECK_EQ(result.data_ack, 4U);
}

void test_checksum_failure_isolates_one_subflow() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    const std::vector<std::uint8_t> valid_payload = test_util::bytes("good");
    mptcp::DssOption valid = mapping_option(0U, 0U, 4U);
    valid.has_checksum = true;
    valid.checksum = mptcp::compute_dss_checksum(valid, valid_payload);
    mptcp::ReceiveResult result =
        receiver.on_packet(1U, 0U, valid_payload, {valid});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "good");
    CHECK_EQ(result.data_ack, 4U);

    const std::vector<std::uint8_t> corrupt_payload = test_util::bytes("bad!");
    mptcp::DssOption bad = mapping_option(4U, 0U, 4U);
    bad.has_checksum = true;
    bad.checksum =
        mptcp::compute_dss_checksum(bad, test_util::bytes("data"));
    result = receiver.on_packet(2U, 0U, corrupt_payload, {bad});
    CHECK(result.status == mptcp::ReceiveStatus::ChecksumFailure);
    CHECK(result.mp_fail);
    CHECK(result.subflow_isolated);
    CHECK(receiver.is_isolated(2U));
    CHECK(!receiver.is_isolated(1U));

    result = receiver.on_packet(
        2U, 4U, test_util::bytes("more"), {mapping_option(4U, 4U, 4U)});
    CHECK(result.status == mptcp::ReceiveStatus::SubflowIsolated);

    result = receiver.on_packet(
        1U, 4U, test_util::bytes("more"), {mapping_option(4U, 4U, 4U)});
    CHECK(result.status == mptcp::ReceiveStatus::Ok);
    CHECK_STR(test_util::text(result.data), "more");
    CHECK_EQ(result.data_ack, 8U);
}

void test_checksum_failure_fallback_policy() {
    mptcp::ReceiverConfig config{};
    config.checksum_failure_policy =
        mptcp::ChecksumFailurePolicy::FallbackToRegularTcp;
    mptcp::Receiver receiver(0U, config);
    CHECK(receiver.add_subflow(1U));

    mptcp::DssOption bad = mapping_option(0U, 0U, 4U);
    bad.has_checksum = true;
    bad.checksum = 0x1234U;
    const mptcp::ReceiveResult result =
        receiver.on_packet(1U, 0U, test_util::bytes("data"), {bad});
    CHECK(result.status == mptcp::ReceiveStatus::ChecksumFailure);
    CHECK(result.fallback_to_tcp);
    CHECK(result.mp_fail);
}

void test_conflicting_mapping_is_rejected() {
    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver
              .on_packet(1U,
                         0U,
                         test_util::bytes("abcd"),
                         {mapping_option(0U, 0U, 4U)})
              .ok());
    const mptcp::ReceiveResult result =
        receiver.on_packet(1U,
                           2U,
                           test_util::bytes("cd"),
                           {mapping_option(8U, 2U, 2U)});
    CHECK(result.status == mptcp::ReceiveStatus::ConflictingMapping);
}

}  // namespace

int main() {
    test_cross_subflow_out_of_order();
    test_one_segment_spans_two_mappings();
    test_segment_spans_consistent_overlapping_mappings();
    test_one_mapping_spans_multiple_packets();
    test_reinjection_overlap_is_deduplicated();
    test_inconsistent_reinjection_is_rejected();
    test_data_fin_waits_for_all_dsn();
    test_data_fin_attached_to_last_payload();
    test_checksum_failure_isolates_one_subflow();
    test_checksum_failure_fallback_policy();
    test_conflicting_mapping_is_rejected();
    return test_util::finish("test_receiver");
}
