#include "mptcp/mptcp.hpp"

#include <cstdio>
#include <string>
#include <vector>

int main() {
    mptcp::SenderConfig sender_config{};
    sender_config.max_segment_size = 8U;
    mptcp::Sender sender(0U, sender_config);
    sender.add_subflow(mptcp::SubflowConfig{1U, false, true, 64U * 1024U, 0U});
    sender.add_subflow(mptcp::SubflowConfig{2U, true, true, 64U * 1024U, 0U});

    const std::string message =
        "MPTCP DSS mapping demo: reinjection, FIN ordering, checksum.";
    const std::vector<std::uint8_t> payload(message.begin(), message.end());
    const std::size_t accepted = sender.send(payload);
    sender.finish();

    std::vector<mptcp::SentSegment> segments = sender.schedule();
    std::printf("accepted=%zu segments=%zu\n", accepted, segments.size());

    mptcp::Receiver receiver;
    receiver.add_subflow(1U);
    receiver.add_subflow(2U);

    std::vector<std::uint8_t> received;
    for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
        const mptcp::DssOption option =
            mptcp::dss_option_for_segment(*it, false, 0U, true);
        const mptcp::ReceiveResult result = receiver.on_packet(
            it->subflow_id,
            it->ssn,
            mptcp::ByteView(it->data),
            {option});
        if (!result.ok() && result.status != mptcp::ReceiveStatus::Duplicate) {
            std::fprintf(stderr, "receive failed\n");
            return 1;
        }
        received.insert(received.end(), result.data.begin(), result.data.end());
    }

    const std::string reassembled(received.begin(), received.end());
    std::printf("received=%zu closed=%s\n",
                received.size(),
                receiver.connection_closed() ? "yes" : "no");
    if (reassembled != message || !receiver.connection_closed()) {
        std::fprintf(stderr, "round trip mismatch\n");
        return 1;
    }
    std::printf("%s\n", reassembled.c_str());
    return 0;
}
