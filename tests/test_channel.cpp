#include "test_framework.hpp"

#include <memory>
#include <string>

#include "rail50159/secure_channel.hpp"

using namespace rail50159;

namespace {

Bytes testKey() {
    return bytesFromString("0123456789abcdef0123456789abcdef");
}

ChannelConfig makeTestConfig(std::uint32_t local_id, std::uint32_t peer_id,
                             ChannelRole role, std::shared_ptr<Clock> clock,
                             std::shared_ptr<NonceSource> nonce_source,
                             std::uint64_t t_max_us, std::uint64_t clock_skew_us,
                             const Bytes& key) {
    ChannelConfig config;
    config.role = role;
    config.local_etcs_id = local_id;
    config.peer_etcs_id = peer_id;
    config.pre_shared_key = key;
    config.t_max_us = t_max_us;
    config.clock_skew_us = clock_skew_us;
    config.receive_window_size = 64U;
    config.clock = std::move(clock);
    config.nonce_source = std::move(nonce_source);
    return config;
}

struct ChannelRig {
    std::shared_ptr<FakeClock> clock_a = std::make_shared<FakeClock>(0);
    std::shared_ptr<FakeClock> clock_b = std::make_shared<FakeClock>(0);
    std::shared_ptr<CounterNonceSource> nonce_a =
        std::make_shared<CounterNonceSource>(1000);
    std::shared_ptr<CounterNonceSource> nonce_b =
        std::make_shared<CounterNonceSource>(2000);
    const Bytes key = testKey();
    FrameCodec codec{key};
    std::unique_ptr<SecureChannel> a;
    std::unique_ptr<SecureChannel> b;

    explicit ChannelRig(std::uint64_t t_max_us = 1'000'000U,
                        std::uint64_t clock_skew_us = 100'000U)
        : a(std::make_unique<SecureChannel>(
              makeTestConfig(1001U, 1002U, ChannelRole::Initiator, clock_a, nonce_a,
                              t_max_us, clock_skew_us, key))),
          b(std::make_unique<SecureChannel>(
              makeTestConfig(1002U, 1001U, ChannelRole::Responder, clock_b, nonce_b,
                              t_max_us, clock_skew_us, key))) {}
};

void completeHandshake(SecureChannel& initiator, SecureChannel& responder) {
    const Bytes hello = initiator.startHandshake();
    ReceiveResult hello_ack = responder.receive(hello);
    R50159_CHECK(hello_ack.ok());
    R50159_CHECK(hello_ack.has_reply);

    ReceiveResult confirm = initiator.receive(hello_ack.reply);
    R50159_CHECK(confirm.ok());
    R50159_CHECK(confirm.has_reply);

    ReceiveResult confirmed = responder.receive(confirm.reply);
    R50159_CHECK(confirmed.ok());
    R50159_CHECK_EQ(initiator.state(), ChannelState::Connected);
    R50159_CHECK_EQ(responder.state(), ChannelState::Connected);
}

void completeHandshake(std::unique_ptr<SecureChannel>& initiator,
                        std::unique_ptr<SecureChannel>& responder) {
    completeHandshake(*initiator, *responder);
}

SecurityHeader dataHeader(std::uint32_t sender, std::uint32_t receiver,
                          std::uint32_t connection, std::uint32_t sequence,
                          std::uint64_t local_timestamp = 0,
                          std::uint64_t echo_timestamp = 0) {
    SecurityHeader header;
    header.type = FrameType::Data;
    header.sender_etcs_id = sender;
    header.receiver_etcs_id = receiver;
    header.connection_instance = connection;
    header.sequence = sequence;
    header.local_timestamp_us = local_timestamp;
    header.echo_timestamp_us = echo_timestamp;
    return header;
}

}  // namespace

R50159_TEST(channel_handshake_data_and_ack_round_trip) {
    ChannelRig rig;
    completeHandshake(rig.a, rig.b);

    const Bytes command = rig.a->sendData("switch-command");
    ReceiveResult inbound = rig.b->receive(command);
    R50159_CHECK(inbound.ok());
    R50159_CHECK(inbound.data_accepted);
    R50159_CHECK_EQ(stringFromBytes(inbound.payload), std::string("switch-command"));
    R50159_CHECK(inbound.has_reply);
    R50159_CHECK_EQ(inbound.accepted_sequence, 0U);

    ReceiveResult ack = rig.a->receive(inbound.reply);
    R50159_CHECK(ack.ok());
    R50159_CHECK_EQ(ack.acknowledged_sequence, 0U);

    const Bytes status = rig.b->sendData("status-ok");
    ReceiveResult reverse = rig.a->receive(status);
    R50159_CHECK(reverse.ok());
    R50159_CHECK(reverse.data_accepted);
    R50159_CHECK_EQ(stringFromBytes(reverse.payload), std::string("status-ok"));
}

R50159_TEST(channel_blocks_replayed_frames) {
    ChannelRig rig;
    completeHandshake(rig.a, rig.b);

    const Bytes first = rig.a->sendData("first");
    R50159_CHECK(rig.b->receive(first).ok());

    const Bytes second = rig.a->sendData("second");
    R50159_CHECK(rig.b->receive(second).ok());

    R50159_CHECK_EQ(rig.b->receive(first).code, ErrorCode::SequenceReplay);
    R50159_CHECK_EQ(rig.b->receive(second).code, ErrorCode::SequenceReplay);
}

R50159_TEST(channel_accepts_out_of_order_window_frame_and_blocks_duplicate) {
    ChannelRig rig;
    completeHandshake(rig.a, rig.b);

    SecurityHeader late_header =
        dataHeader(1001U, 1002U, rig.a->connectionInstance(), 1U);
    const Bytes sequence_one =
        rig.codec.seal(late_header, bytesFromString("sequence-one"));

    ReceiveResult first_late = rig.b->receive(sequence_one);
    R50159_CHECK(first_late.ok());
    R50159_CHECK_EQ(stringFromBytes(first_late.payload), std::string("sequence-one"));

    R50159_CHECK_EQ(rig.b->receive(sequence_one).code, ErrorCode::SequenceDuplicate);

    SecurityHeader gap_header =
        dataHeader(1001U, 1002U, rig.a->connectionInstance(), 0U);
    const Bytes sequence_zero =
        rig.codec.seal(gap_header, bytesFromString("sequence-zero"));
    ReceiveResult gap_result = rig.b->receive(sequence_zero);
    R50159_CHECK(gap_result.ok());
    R50159_CHECK_EQ(stringFromBytes(gap_result.payload), std::string("sequence-zero"));

    R50159_CHECK_EQ(rig.b->receive(sequence_zero).code, ErrorCode::SequenceReplay);
}

R50159_TEST(channel_rejects_timeout_stale_injection) {
    ChannelRig rig(1000U, 100U);
    completeHandshake(rig.a, rig.b);

    const Bytes stale_frame = rig.a->sendData("stale-injection");
    rig.clock_b->advance(5000U);

    ReceiveResult result = rig.b->receive(stale_frame);
    R50159_CHECK_EQ(result.code, ErrorCode::TimestampExpired);
}

R50159_TEST(channel_rejects_round_trip_time_over_t_max) {
    const Bytes key = testKey();
    auto clock = std::make_shared<FakeClock>(0);
    auto initiator_nonces = std::make_shared<CounterNonceSource>(3000);
    auto responder_nonces = std::make_shared<CounterNonceSource>(4000);

    SecureChannel initiator(makeTestConfig(1001U, 1002U, ChannelRole::Initiator, clock,
                                           initiator_nonces, 1000U, 100U, key));
    SecureChannel responder(makeTestConfig(1002U, 1001U, ChannelRole::Responder, clock,
                                           responder_nonces, 1000U, 100U, key));
    completeHandshake(initiator, responder);

    clock->set(100U);
    const Bytes data = initiator.sendData("rtt-measurement");
    R50159_CHECK(responder.receive(data).ok());

    clock->set(2000U);
    SecurityHeader delayed_ack =
        dataHeader(1002U, 1001U, initiator.connectionInstance(), 0U, 2000U, 100U);
    delayed_ack.type = FrameType::Ack;
    const Bytes late_ack =
        FrameCodec(key).seal(delayed_ack, encodeAckPayload(0U));

    ReceiveResult result = initiator.receive(late_ack);
    R50159_CHECK_EQ(result.code, ErrorCode::RttExceeded);
}

R50159_TEST(channel_rejects_crc_only_authentication_downgrade) {
    ChannelRig rig;
    completeHandshake(rig.a, rig.b);

    SecurityHeader downgraded =
        dataHeader(1001U, 1002U, rig.a->connectionInstance(), 10U);
    downgraded.auth_suite = AuthSuite::Crc32;
    const Bytes forged =
        FrameCodec::encodeCrcOnly(downgraded, bytesFromString("crc-only-forgery"));

    ReceiveResult result = rig.b->receive(forged);
    R50159_CHECK_EQ(result.code, ErrorCode::DowngradeRejected);
}

R50159_TEST(channel_detects_reflection_loop) {
    ChannelRig rig;
    const Bytes hello = rig.a->startHandshake();

    ReceiveResult reflected = rig.a->receive(hello);
    R50159_CHECK_EQ(reflected.code, ErrorCode::ReflectionDetected);
}

R50159_TEST(channel_rejects_cross_channel_identity_and_connection_spoofing) {
    ChannelRig rig;
    completeHandshake(rig.a, rig.b);

    SecurityHeader wrong_sender =
        dataHeader(7777U, 1002U, rig.a->connectionInstance(), 0U);
    const Bytes wrong_sender_frame =
        rig.codec.seal(wrong_sender, bytesFromString("wrong-sender"));
    R50159_CHECK_EQ(rig.b->receive(wrong_sender_frame).code, ErrorCode::SenderIdMismatch);

    SecurityHeader wrong_receiver =
        dataHeader(1001U, 8888U, rig.a->connectionInstance(), 0U);
    const Bytes wrong_receiver_frame =
        rig.codec.seal(wrong_receiver, bytesFromString("wrong-receiver"));
    R50159_CHECK_EQ(rig.b->receive(wrong_receiver_frame).code,
                    ErrorCode::ReceiverIdMismatch);

    SecurityHeader wrong_connection = dataHeader(1001U, 1002U, 0x12345678U, 0U);
    const Bytes wrong_connection_frame =
        rig.codec.seal(wrong_connection, bytesFromString("wrong-connection"));
    R50159_CHECK_EQ(rig.b->receive(wrong_connection_frame).code,
                    ErrorCode::ConnectionMismatch);
}

R50159_TEST(channel_rejects_handshake_nonce_mismatch) {
    const Bytes key = testKey();
    auto clock = std::make_shared<FakeClock>(0);
    ChannelConfig config = makeTestConfig(1001U, 1002U, ChannelRole::Initiator, clock,
                                           std::make_shared<CounterNonceSource>(200),
                                           1'000'000U, 100'000U, key);
    config.connection_instance = 42U;
    SecureChannel initiator(config);

    R50159_CHECK(!initiator.startHandshake().empty());

    SecurityHeader rogue_ack;
    rogue_ack.type = FrameType::HelloAck;
    rogue_ack.sender_etcs_id = 1002U;
    rogue_ack.receiver_etcs_id = 1001U;
    rogue_ack.connection_instance = 42U;
    rogue_ack.nonce = 999U;
    const Bytes rogue_payload = encodeHelloAckPayload(999U, 12345U);
    const Bytes rogue_frame = FrameCodec(key).seal(rogue_ack, rogue_payload);

    ReceiveResult result = initiator.receive(rogue_frame);
    R50159_CHECK_EQ(result.code, ErrorCode::HandshakeNonceMismatch);
    R50159_CHECK_EQ(initiator.state(), ChannelState::Handshaking);
}

R50159_TEST(channel_verifies_close_ack_and_blocks_after_close) {
    ChannelRig rig;
    completeHandshake(rig.a, rig.b);

    const Bytes close_request = rig.a->requestClose();
    ReceiveResult close_on_responder = rig.b->receive(close_request);
    R50159_CHECK(close_on_responder.ok());
    R50159_CHECK(close_on_responder.has_reply);
    R50159_CHECK_EQ(rig.b->state(), ChannelState::Closed);

    SecurityHeader wrong_close_ack;
    wrong_close_ack.type = FrameType::CloseAck;
    wrong_close_ack.sender_etcs_id = 1002U;
    wrong_close_ack.receiver_etcs_id = 1001U;
    wrong_close_ack.connection_instance = rig.a->connectionInstance();
    wrong_close_ack.nonce = 777U;
    const Bytes wrong_ack_frame =
        rig.codec.seal(wrong_close_ack, encodeConfirmPayload(777U));

    ReceiveResult wrong_ack_result = rig.a->receive(wrong_ack_frame);
    R50159_CHECK_EQ(wrong_ack_result.code, ErrorCode::CloseNonceMismatch);
    R50159_CHECK_EQ(rig.a->state(), ChannelState::Closing);

    ReceiveResult close_ack_result = rig.a->receive(close_on_responder.reply);
    R50159_CHECK(close_ack_result.ok());
    R50159_CHECK_EQ(rig.a->state(), ChannelState::Closed);

    SecurityHeader after_close =
        dataHeader(1001U, 1002U, rig.a->connectionInstance(), 42U);
    const Bytes after_close_frame =
        rig.codec.seal(after_close, bytesFromString("after-close"));
    ReceiveResult after_close_result = rig.b->receive(after_close_frame);
    R50159_CHECK_EQ(after_close_result.code, ErrorCode::ChannelClosed);
}
