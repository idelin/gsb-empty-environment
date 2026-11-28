#include "mptcp/mptcp.hpp"

#include "test_util.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

void test_sender_to_receiver_out_of_order() {
    mptcp::SenderConfig sender_config{};
    sender_config.max_segment_size = 5U;
    mptcp::Sender sender(0U, sender_config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 100U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 200U}));

    const std::vector<std::uint8_t> payload =
        test_util::bytes("0123456789abcdefghij");
    CHECK_EQ(sender.send(payload), payload.size());
    sender.finish();
    const std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK(segments.size() > 1U);

    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    std::vector<std::uint8_t> delivered;
    bool fin = false;
    for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
        const mptcp::DssOption option = mptcp::dss_option_for_segment(*it);
        const mptcp::ReceiveResult result = receiver.on_packet(
            it->subflow_id, it->ssn, mptcp::ByteView(it->data), {option});
        CHECK(result.status == mptcp::ReceiveStatus::Ok ||
              result.status == mptcp::ReceiveStatus::Duplicate);
        delivered.insert(delivered.end(), result.data.begin(), result.data.end());
        fin = fin || result.data_fin;
    }

    CHECK_STR(test_util::text(delivered), test_util::text(payload));
    CHECK(fin);
    CHECK(receiver.connection_closed());
    CHECK_EQ(receiver.data_ack(), payload.size() + 1U);

    for (const mptcp::SentSegment& segment : segments) {
        const std::uint32_t ack =
            segment.ssn + segment.data_level_length;
        CHECK(sender.on_tcp_ack(segment.subflow_id, ack).status ==
              mptcp::SendStatus::Ok);
    }
    CHECK_EQ(sender.data_ack(), payload.size() + 1U);
    CHECK(sender.all_acked());
}

void test_reinjection_end_to_end() {
    mptcp::SenderConfig sender_config{};
    sender_config.max_segment_size = 5U;
    mptcp::Sender sender(0U, sender_config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 100U}));

    const std::vector<std::uint8_t> payload =
        test_util::bytes("0123456789");
    CHECK_EQ(sender.send(payload), payload.size());
    const std::vector<mptcp::SentSegment> slow = sender.schedule();
    CHECK_EQ(slow.size(), 2U);

    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 500U}));
    const mptcp::ReinjectResult reinjected =
        sender.reinject(1U, 0U, payload.size(), 2U);
    CHECK(reinjected.status == mptcp::SendStatus::Ok);
    CHECK_EQ(reinjected.segments.size(), 2U);

    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    std::vector<std::uint8_t> delivered;
    for (const mptcp::SentSegment& segment : slow) {
        if (segment.dsn != 5U) {
            continue;
        }
        const mptcp::ReceiveResult result = receiver.on_packet(
            segment.subflow_id,
            segment.ssn,
            mptcp::ByteView(segment.data),
            {mptcp::dss_option_for_segment(segment)});
        CHECK(result.status == mptcp::ReceiveStatus::Ok ||
              result.status == mptcp::ReceiveStatus::Duplicate);
        delivered.insert(delivered.end(), result.data.begin(), result.data.end());
    }
    CHECK(delivered.empty());

    for (const mptcp::SentSegment& segment : reinjected.segments) {
        const mptcp::ReceiveResult result = receiver.on_packet(
            segment.subflow_id,
            segment.ssn,
            mptcp::ByteView(segment.data),
            {mptcp::dss_option_for_segment(segment)});
        CHECK(result.status == mptcp::ReceiveStatus::Ok ||
              result.status == mptcp::ReceiveStatus::Duplicate);
        delivered.insert(delivered.end(), result.data.begin(), result.data.end());
    }
    CHECK_STR(test_util::text(delivered), test_util::text(payload));
    CHECK_EQ(receiver.data_ack(), payload.size());

    for (const mptcp::SentSegment& segment : slow) {
        const mptcp::ReceiveResult result = receiver.on_packet(
            segment.subflow_id,
            segment.ssn,
            mptcp::ByteView(segment.data),
            {mptcp::dss_option_for_segment(segment)});
        CHECK(result.status == mptcp::ReceiveStatus::Ok ||
              result.status == mptcp::ReceiveStatus::Duplicate);
        CHECK(result.data.empty());
    }
    CHECK_EQ(receiver.data_ack(), payload.size());

    CHECK_EQ(sender.on_tcp_ack(2U, 510U).data_ack, 10U);
}

void test_checksum_end_to_end_and_isolation() {
    mptcp::SenderConfig sender_config{};
    sender_config.max_segment_size = 4U;
    mptcp::Sender sender(0U, sender_config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 0U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 0U}));

    CHECK_EQ(sender.send(test_util::bytes("abcdefgh")), 8U);
    const std::vector<mptcp::SentSegment> segments = sender.schedule();
    CHECK_EQ(segments.size(), 2U);

    mptcp::Receiver receiver;
    CHECK(receiver.add_subflow(1U));
    CHECK(receiver.add_subflow(2U));

    for (const mptcp::SentSegment& segment : segments) {
        mptcp::DssOption option =
            mptcp::dss_option_for_segment(segment, false, 0U, true);
        std::vector<std::uint8_t> wire = mptcp::encode_dss(option);
        const mptcp::ReceiveResult result = receiver.on_raw_packet(
            segment.subflow_id,
            segment.ssn,
            mptcp::ByteView(segment.data),
            {mptcp::ByteView(wire)});
        CHECK(result.status == mptcp::ReceiveStatus::Ok);
    }
    CHECK_EQ(receiver.data_ack(), 8U);

    const mptcp::SentSegment corrupt_source{2U,
                                            8U,
                                            8U,
                                            2U,
                                            test_util::bytes("XY"),
                                            false};
    mptcp::DssOption bad =
        mptcp::dss_option_for_segment(corrupt_source, false, 0U, true);
    const std::vector<std::uint8_t> wrong = test_util::bytes("XZ");
    const mptcp::ReceiveResult bad_result = receiver.on_packet(
        2U, 8U, mptcp::ByteView(wrong), {bad});
    CHECK(bad_result.status == mptcp::ReceiveStatus::ChecksumFailure);
    CHECK(bad_result.mp_fail);
    CHECK(receiver.is_isolated(2U));
    CHECK(!receiver.is_isolated(1U));
}

void test_randomized_cross_subflow_reordering() {
    mptcp::SenderConfig sender_config{};
    sender_config.max_segment_size = 7U;
    mptcp::Sender sender(0U, sender_config);
    CHECK(sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 1U << 20U, 900U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{2U, false, true, 1U << 20U, 1800U}));
    CHECK(sender.add_subflow(mptcp::SubflowConfig{3U, true, true, 1U << 20U, 2700U}));

    std::string message;
    for (int i = 0; i < 157; ++i) {
        message.push_back(static_cast<char>('a' + (i % 26)));
    }
    const std::vector<std::uint8_t> payload =
        test_util::bytes(message);
    CHECK_EQ(sender.send(payload), payload.size());
    sender.finish();
    const std::vector<mptcp::SentSegment> original = sender.schedule();

    for (std::uint64_t seed = 1U; seed <= 5U; ++seed) {
        std::vector<mptcp::SentSegment> shuffled = original;
        std::uint64_t state = seed * 0x9E3779B97F4A7C15ULL;
        for (std::size_t i = shuffled.size(); i > 1U; --i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            const std::size_t index = static_cast<std::size_t>(
                state % static_cast<std::uint64_t>(i));
            std::swap(shuffled[i - 1U], shuffled[index]);
        }

        mptcp::Receiver receiver;
        CHECK(receiver.add_subflow(1U));
        CHECK(receiver.add_subflow(2U));
        CHECK(receiver.add_subflow(3U));
        std::vector<std::uint8_t> delivered;
        bool fin = false;
        for (const mptcp::SentSegment& segment : shuffled) {
            const mptcp::ReceiveResult result = receiver.on_packet(
                segment.subflow_id,
                segment.ssn,
                mptcp::ByteView(segment.data),
                {mptcp::dss_option_for_segment(segment)});
            CHECK(result.ok());
            delivered.insert(delivered.end(),
                             result.data.begin(),
                             result.data.end());
            fin = fin || result.data_fin;
        }
        CHECK_STR(test_util::text(delivered), message);
        CHECK(fin);
        CHECK(receiver.connection_closed());
        CHECK_EQ(receiver.data_ack(), payload.size() + 1U);
    }
}

}  // namespace

int main() {
    test_sender_to_receiver_out_of_order();
    test_reinjection_end_to_end();
    test_checksum_end_to_end_and_isolation();
    test_randomized_cross_subflow_reordering();
    return test_util::finish("test_integration");
}
