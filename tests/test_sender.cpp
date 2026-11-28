#include "mptcp/sender.hpp"

#include "test_util.hpp"

#include <cstdint>
#include <vector>

namespace {

void test_primary_before_backup() {
    mptcp::Sender sender;
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, true, true, 1U << 20U, 0U}));

    CHECK_EQ(sender.send(test_util::bytes("0123456789")), 10U);
    std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_EQ(segments[0].subflow_id, 1U);

    CHECK(sender.isolate_subflow(1U));
    CHECK_EQ(sender.send(test_util::bytes("abcdefghij")), 10U);
    segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_EQ(segments[0].subflow_id, 2U);
    CHECK_STR(test_util::text(segments[0].data), "abcdefghij");
}

void test_reinject_unacked_range() {
    mptcp::SenderConfig config{};
    config.max_segment_size = 10U;
    mptcp::Sender sender(0U, config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));

    CHECK_EQ(sender.send(test_util::bytes("0123456789abcdefghij")), 20U);
    std::vector<mptcp::SentSegment> slow = sender.schedule();
    CHECK_EQ(slow.size(), 2U);
    CHECK_EQ(slow[0].dsn, 0U);
    CHECK_EQ(slow[1].dsn, 10U);
    CHECK_EQ(slow[0].subflow_id, 1U);
    CHECK_EQ(slow[1].subflow_id, 1U);
    CHECK_EQ(sender.data_ack(), 0U);

    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 0U}));
    const mptcp::ReinjectResult reinjected =
        sender.reinject(1U, 0U, 20U, 2U);
    CHECK(reinjected.status == mptcp::SendStatus::Ok);
    CHECK_EQ(reinjected.segments.size(), 2U);
    CHECK_EQ(reinjected.segments[0].subflow_id, 2U);
    CHECK_EQ(reinjected.segments[0].dsn, 0U);
    CHECK_EQ(reinjected.segments[1].dsn, 10U);
    CHECK_STR(test_util::text(reinjected.segments[0].data), "0123456789");
    CHECK_EQ(sender.data_ack(), 0U);
    CHECK(sender.find_mapping(1U, 0U) != nullptr);
    CHECK(sender.find_mapping(2U, 0U) != nullptr);
    CHECK_EQ(sender.find_mapping(2U, 0U)->dsn, 0U);
    CHECK_EQ(sender.find_mapping(2U, 0U)->data_level_length, 10U);

    const mptcp::AckResult ack = sender.on_tcp_ack(2U, 20U);
    CHECK(ack.status == mptcp::SendStatus::Ok);
    CHECK_EQ(ack.data_ack, 20U);
    CHECK_EQ(sender.data_ack(), 20U);

    const mptcp::ReinjectResult again =
        sender.reinject(1U, 0U, 10U, 2U);
    CHECK(again.status == mptcp::SendStatus::AlreadyAcked);
}

void test_partial_tcp_ack_advances_data_ack() {
    mptcp::Sender sender;
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK_EQ(sender.send(test_util::bytes("abcdefghij")), 10U);
    const std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);

    mptcp::AckResult ack = sender.on_tcp_ack(1U, 4U);
    CHECK(ack.status == mptcp::SendStatus::Ok);
    CHECK_EQ(ack.data_ack, 4U);
    CHECK_EQ(sender.find_mapping(1U, 0U)->acked_length, 4U);
    CHECK_EQ(sender.subflow_inflight(1U), 6U);

    ack = sender.on_tcp_ack(1U, 10U);
    CHECK_EQ(ack.data_ack, 10U);
    CHECK(sender.all_acked());
}

void test_send_window_backpressure() {
    mptcp::SenderConfig config{};
    config.send_window = 10U;
    config.max_segment_size = 4U;
    mptcp::Sender sender(0U, config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));

    CHECK_EQ(sender.send(test_util::bytes("0123456789abcdefghij")), 10U);
    CHECK_EQ(sender.available_window(), 0U);
    const std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 3U);
    CHECK_EQ(segments[0].data.size(), 4U);
    CHECK_EQ(segments[1].data.size(), 4U);
    CHECK_EQ(segments[2].data.size(), 2U);
    CHECK_EQ(sender.send(test_util::bytes("x")), 0U);

    CHECK_EQ(sender.on_tcp_ack(1U, 10U).data_ack, 10U);
    CHECK_EQ(sender.available_window(), 10U);
    CHECK_EQ(sender.send(test_util::bytes("klmno")), 5U);
}

void test_data_fin_with_and_without_payload() {
    mptcp::Sender sender;
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK_EQ(sender.send(test_util::bytes("abc")), 3U);
    sender.finish();
    std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_STR(test_util::text(segments[0].data), "abc");
    CHECK(segments[0].data_fin);
    CHECK_EQ(segments[0].data_level_length, 4U);
    CHECK_EQ(sender.fin_dsn(), 3U);
    CHECK_EQ(sender.next_dsn(), 4U);

    const mptcp::AckResult ack = sender.on_tcp_ack(1U, 4U);
    CHECK_EQ(ack.data_ack, 4U);
    CHECK(ack.fin_acked);
    CHECK(sender.fin_acked());
    CHECK(sender.all_acked());

    mptcp::Sender fin_only;
    CHECK(fin_only.add_subflow(
        mptcp::SubflowConfig{7U, false, true, 1U << 20U, 0U}));
    fin_only.finish();
    segments = fin_only.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK(segments[0].data.empty());
    CHECK(segments[0].data_fin);
    CHECK_EQ(segments[0].data_level_length, 1U);
    CHECK_EQ(fin_only.fin_dsn(), 0U);
    CHECK_EQ(fin_only.next_dsn(), 1U);
}

void test_peer_data_ack() {
    mptcp::Sender sender;
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK_EQ(sender.send(test_util::bytes("abcdef")), 6U);
    CHECK_EQ(sender.schedule().size(), 1U);
    CHECK_EQ(sender.on_data_ack(3U).data_ack, 3U);
    CHECK_EQ(sender.on_data_ack(9U).status, mptcp::SendStatus::InvalidRange);
    CHECK_EQ(sender.on_data_ack(6U).data_ack, 6U);
}

void test_backup_used_when_primary_cwnd_exhausted() {
    mptcp::SenderConfig config{};
    config.max_segment_size = 4U;
    mptcp::Sender sender(0U, config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 4U, 0U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, true, true, 100U, 0U}));

    CHECK_EQ(sender.send(test_util::bytes("abcdefgh")), 8U);
    const std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 2U);
    CHECK_EQ(segments[0].subflow_id, 1U);
    CHECK_EQ(segments[1].subflow_id, 2U);
}

void test_partial_reinject_only_unacked_tail() {
    mptcp::SenderConfig config{};
    config.max_segment_size = 10U;
    mptcp::Sender sender(0U, config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK_EQ(sender.send(test_util::bytes("0123456789abcdefghij")), 20U);
    CHECK_EQ(sender.schedule().size(), 2U);

    CHECK_EQ(sender.on_tcp_ack(1U, 10U).data_ack, 10U);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 0U}));
    const mptcp::ReinjectResult result =
        sender.reinject(1U, 0U, 20U, 2U);
    CHECK(result.status == mptcp::SendStatus::Ok);
    CHECK_EQ(result.segments.size(), 1U);
    CHECK_EQ(result.segments[0].dsn, 10U);
    CHECK_STR(test_util::text(result.segments[0].data), "abcdefghij");
}

void test_peer_data_ack_releases_cwnd() {
    mptcp::SenderConfig config{};
    config.max_segment_size = 4U;
    mptcp::Sender sender(0U, config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 4U, 0U}));
    CHECK_EQ(sender.send(test_util::bytes("abcdefgh")), 8U);

    std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_EQ(sender.subflow_inflight(1U), 4U);
    CHECK_EQ(sender.on_data_ack(4U).data_ack, 4U);
    CHECK_EQ(sender.subflow_inflight(1U), 0U);

    segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_EQ(segments[0].dsn, 4U);
}

void test_dynamic_mp_prio_backup() {
    mptcp::Sender sender;
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 0U}));
    CHECK(sender.set_subflow_backup(1U, true));
    CHECK(sender.is_subflow_backup(1U));

    CHECK_EQ(sender.send(test_util::bytes("abcd")), 4U);
    std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_EQ(segments[0].subflow_id, 2U);

    CHECK(sender.isolate_subflow(2U));
    CHECK_EQ(sender.send(test_util::bytes("efgh")), 4U);
    segments = sender.schedule();
    CHECK_EQ(segments.size(), 1U);
    CHECK_EQ(segments[0].subflow_id, 1U);
}

}  // namespace

int main() {
    test_primary_before_backup();
    test_reinject_unacked_range();
    test_partial_tcp_ack_advances_data_ack();
    test_send_window_backpressure();
    test_data_fin_with_and_without_payload();
    test_peer_data_ack();
    test_backup_used_when_primary_cwnd_exhausted();
    test_partial_reinject_only_unacked_tail();
    test_peer_data_ack_releases_cwnd();
    test_dynamic_mp_prio_backup();
    return test_util::finish("test_sender");
}
