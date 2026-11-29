#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <ibrc/ibrc.hpp>

namespace {

void bring_up(ibrc::RcQp& qp) {
    if (!qp.init() || !qp.rtr() || !qp.rts()) {
        std::cerr << "failed to bring up QP\n";
        std::exit(1);
    }
}

void pump(ibrc::RcQp& a, ibrc::RcQp& b) {
    for (int round = 0; round < 32; ++round) {
        for (const ibrc::Packet& packet : a.poll(0)) {
            b.receive(packet, 0);
        }
        for (const ibrc::Packet& packet : b.poll(0)) {
            a.receive(packet, 0);
        }
    }
}

}  // namespace

int main() {
    ibrc::QpConfig a_config;
    a_config.local_qp = 1;
    a_config.remote_qp = 2;
    a_config.mtu = 8;
    ibrc::QpConfig b_config;
    b_config.local_qp = 2;
    b_config.remote_qp = 1;
    b_config.mtu = 8;

    ibrc::RcQp initiator(a_config);
    ibrc::RcQp responder(b_config);
    bring_up(initiator);
    bring_up(responder);

    const std::string greeting = "hello reliable RC";
    std::vector<std::uint8_t> payload(greeting.begin(), greeting.end());
    if (!responder.post_recv(1, 64) ||
        !initiator.post_send(ibrc::WorkRequest::make_send(1, payload))) {
        std::cerr << "failed to post work requests\n";
        return 1;
    }
    pump(initiator, responder);

    for (const ibrc::SendCompletion& completion :
         initiator.take_send_completions()) {
        std::cout << "send wr " << completion.wr_id
                  << (completion.success ? " completed\n" : " failed\n");
    }
    for (const ibrc::RecvCompletion& completion :
         responder.take_recv_completions()) {
        const std::string received(completion.data.begin(),
                                   completion.data.end());
        std::cout << "recv wr " << completion.wr_id << ": " << received
                  << '\n';
    }
    return 0;
}
