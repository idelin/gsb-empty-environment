#pragma once

#include <cstdint>
#include <vector>

#include "ibrc/ibrc.hpp"
#include "test_framework.hpp"

namespace qp_test {

inline ibrc::QpConfig make_config(std::uint32_t local_qp,
                                  std::uint32_t remote_qp,
                                  std::uint32_t mtu,
                                  std::uint32_t psn_base,
                                  std::uint32_t window = 32) {
    ibrc::QpConfig config;
    config.local_qp = local_qp;
    config.remote_qp = remote_qp;
    config.mtu = mtu;
    config.max_outstanding_packets = window;
    config.initial_send_psn = psn_base;
    config.initial_expected_psn = psn_base;
    config.retransmit_timeout_us = 1000000;
    return config;
}

inline void bring_up(ibrc::RcQp& qp) {
    CHECK(qp.init());
    CHECK(qp.rtr());
    CHECK(qp.rts());
}

inline void deliver(const std::vector<ibrc::Packet>& packets, ibrc::RcQp& to,
                    std::uint64_t now_us) {
    for (const ibrc::Packet& packet : packets) {
        to.receive(packet, now_us);
    }
}

inline void step(ibrc::RcQp& a, ibrc::RcQp& b, std::uint64_t now_us) {
    const std::vector<ibrc::Packet> from_a = a.poll(now_us);
    deliver(from_a, b, now_us);
    const std::vector<ibrc::Packet> from_b = b.poll(now_us);
    deliver(from_b, a, now_us);
}

inline void pump(ibrc::RcQp& a, ibrc::RcQp& b, std::uint64_t now_us,
                 int rounds = 32) {
    for (int index = 0; index < rounds; ++index) {
        step(a, b, now_us);
    }
}

}  // namespace qp_test
