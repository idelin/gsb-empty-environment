#pragma once

#include "tcfq/tcfq.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace tcfq_test {

inline tcfq::FlowKey make_key(std::uint32_t src_addr, std::uint16_t src_port,
                              std::uint32_t dst_addr, std::uint16_t dst_port,
                              std::uint8_t protocol = 6) {
    return tcfq::FlowKey::ipv4(src_addr, src_port, dst_addr, dst_port, protocol);
}

inline tcfq::Packet make_packet(const tcfq::FlowKey& flow, std::uint32_t size,
                                tcfq::PacketId id = 0,
                                tcfq::Nanoseconds tstamp_ns = 0) {
    tcfq::Packet packet;
    packet.id = id;
    packet.flow = flow;
    packet.size_bytes = size;
    packet.tstamp_ns = tstamp_ns;
    return packet;
}

struct Record {
    tcfq::PacketId packet_id;
    tcfq::FlowId flow_id;
    tcfq::Nanoseconds dequeue_ns;
    tcfq::Nanoseconds edt_ns;
    std::uint32_t size_bytes;
};

// Advance the virtual clock in fixed steps and drain every legal packet at
// each step. Returns delivery records in scheduling order.
inline std::vector<Record> run_clock(tcfq::FqScheduler& scheduler,
                                     tcfq::Nanoseconds step_ns,
                                     tcfq::Nanoseconds until_ns) {
    std::vector<Record> records;
    for (tcfq::Nanoseconds now = 0; now <= until_ns; now += step_ns) {
        scheduler.advance_to(now);
        std::vector<tcfq::DequeuedPacket> delivered = scheduler.drain(now);
        for (const tcfq::DequeuedPacket& packet : delivered) {
            records.push_back(Record{packet.packet_id, packet.flow_id,
                                      packet.dequeue_ns, packet.edt_ns,
                                      packet.size_bytes});
        }
    }
    return records;
}

inline std::vector<Record> records_for_flow(const std::vector<Record>& records,
                                            tcfq::FlowId flow_id) {
    std::vector<Record> result;
    for (const Record& record : records) {
        if (record.flow_id == flow_id) {
            result.push_back(record);
        }
    }
    return result;
}

// Observed pacing rate (bytes/s) for one flow from its delivery records.
// The estimator counts the bytes carried by the inter-departure intervals
// (all packets except the first) over the first->last departure span, which
// is the discrete equivalent of `packet_size / EDT_spacing` and avoids the
// one-packet endpoint bias of `n*size / span`.
inline double measured_rate_bps(const std::vector<Record>& records,
                                tcfq::FlowId flow_id) {
    std::vector<Record> mine = records_for_flow(records, flow_id);
    std::sort(mine.begin(), mine.end(),
              [](const Record& lhs, const Record& rhs) {
                  if (lhs.dequeue_ns != rhs.dequeue_ns) {
                      return lhs.dequeue_ns < rhs.dequeue_ns;
                  }
                  return lhs.packet_id < rhs.packet_id;
              });
    if (mine.size() < 2) {
        return 0.0;
    }
    const tcfq::Nanoseconds span =
        mine.back().dequeue_ns - mine.front().dequeue_ns;
    if (span <= 0) {
        return 0.0;
    }
    tcfq::ByteCount bytes = 0;
    for (std::size_t i = 1; i < mine.size(); ++i) {
        bytes += mine[i].size_bytes;
    }
    return static_cast<double>(bytes) * 1'000'000'000.0 /
           static_cast<double>(span);
}

inline std::size_t count_flow(const std::vector<Record>& records,
                              tcfq::FlowId flow_id) {
    std::size_t count = 0;
    for (const Record& record : records) {
        if (record.flow_id == flow_id) {
            ++count;
        }
    }
    return count;
}

} // namespace tcfq_test
