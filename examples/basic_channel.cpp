#include <iostream>
#include <string>

#include "rail50159/secure_channel.hpp"

using namespace rail50159;

namespace {

const Bytes kSharedKey = bytesFromString("example-en50159-key-0123456789abcdef");

void printFailure(const char* stage, const ReceiveResult& result) {
    std::cerr << stage << " failed: " << errorText(result.code) << " - "
              << result.detail << '\n';
}

}  // namespace

int main() {
    ChannelConfig client_config;
    client_config.role = ChannelRole::Initiator;
    client_config.local_etcs_id = 1001U;
    client_config.peer_etcs_id = 1002U;
    client_config.pre_shared_key = kSharedKey;
    client_config.t_max_us = 5'000'000U;

    ChannelConfig server_config;
    server_config.role = ChannelRole::Responder;
    server_config.local_etcs_id = 1002U;
    server_config.peer_etcs_id = 1001U;
    server_config.pre_shared_key = kSharedKey;
    server_config.t_max_us = 5'000'000U;

    SecureChannel client(client_config);
    SecureChannel server(server_config);

    const Bytes hello = client.startHandshake();
    ReceiveResult hello_ack = server.receive(hello);
    if (!hello_ack.ok() || !hello_ack.has_reply) {
        printFailure("Hello", hello_ack);
        return 1;
    }

    ReceiveResult confirm = client.receive(hello_ack.reply);
    if (!confirm.ok() || !confirm.has_reply) {
        printFailure("HelloAck", confirm);
        return 1;
    }

    ReceiveResult handshake_done = server.receive(confirm.reply);
    if (!handshake_done.ok()) {
        printFailure("HandshakeConfirm", handshake_done);
        return 1;
    }

    const Bytes data = client.sendData("EN 50159 Category 3 secure frame");
    ReceiveResult data_result = server.receive(data);
    if (!data_result.ok() || !data_result.data_accepted) {
        printFailure("Data", data_result);
        return 1;
    }

    std::cout << "Server delivered payload: " << stringFromBytes(data_result.payload) << '\n';

    ReceiveResult ack_result = client.receive(data_result.reply);
    if (!ack_result.ok()) {
        printFailure("Ack", ack_result);
        return 1;
    }
    std::cout << "Client processed ACK for sequence " << ack_result.acknowledged_sequence
              << '\n';

    const Bytes close_request = client.requestClose();
    ReceiveResult close_ack = server.receive(close_request);
    if (!close_ack.ok() || !close_ack.has_reply) {
        printFailure("CloseRequest", close_ack);
        return 1;
    }

    ReceiveResult close_done = client.receive(close_ack.reply);
    if (!close_done.ok()) {
        printFailure("CloseAck", close_done);
        return 1;
    }

    std::cout << "Handshake, authenticated data, ACK and close completed.\n";
    return 0;
}
