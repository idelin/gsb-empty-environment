#include "test_helpers.hpp"

using namespace s2;
using namespace s2_test;
using UnicastDiagnostics = S2Endpoint::UnicastDiagnostics;
using MulticastDiagnostics = S2Endpoint::MulticastDiagnostics;

void test_sequence_window_wrap_and_replay() {
    SequenceWindow8 window(32);
    std::uint8_t sequence = 254;
    for (int index = 0; index < 4; ++index) {
        S2_CHECK(window.accept(sequence));
        sequence = static_cast<std::uint8_t>(sequence + 1);
    }
    S2_CHECK_EQ(sequence, static_cast<std::uint8_t>(2));
    S2_CHECK_EQ(window.newest(), static_cast<std::uint8_t>(1));

    S2_CHECK(!window.accept(255));
    S2_CHECK(!window.accept(0));
    S2_CHECK(!window.accept(1));

    S2_CHECK(window.accept(253));
    S2_CHECK(!window.accept(253));
    S2_CHECK(!window.accept(200));

    SequenceWindow8 long_window(32);
    std::uint8_t long_sequence = 220;
    for (int index = 0; index < 40; ++index) {
        S2_CHECK(long_window.accept(long_sequence));
        long_sequence = static_cast<std::uint8_t>(long_sequence + 1);
    }
    S2_CHECK_EQ(long_window.newest(), static_cast<std::uint8_t>(3));
    S2_CHECK(!long_window.accept(220));
    S2_CHECK(!long_window.accept(255));
    S2_CHECK(!long_window.accept(0));
    S2_CHECK(!long_window.accept(3));
    S2_CHECK(long_window.accept(4));

    SequenceWindow8 rollback_window(16);
    SequenceWindow8::Snapshot snapshot = rollback_window.snapshot();
    S2_CHECK(rollback_window.accept(255));
    rollback_window.restore(snapshot);
    S2_CHECK(rollback_window.accept(255));
    S2_CHECK(!rollback_window.accept(255));
}

void test_unicast_eight_bit_wrap_end_to_end() {
    UnicastPair pair = UnicastPair::create();
    pair.sender->setUnicastTxSequence(1, 2, 254);

    std::vector<ByteVector> wires;
    const std::uint8_t expected_sequences[4] = {254, 255, 0, 1};
    for (int index = 0; index < 4; ++index) {
        ByteVector payload = s2_test::asBytes("wrap-frame-" + std::to_string(index));
        ByteVector wire;
        std::uint8_t used_sequence = 0;
        S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                                  ByteSpan(payload), wire, &used_sequence),
                        S2Status::Ok);
        S2_CHECK_EQ(used_sequence, expected_sequences[index]);
        wires.push_back(std::move(wire));

        ByteVector plaintext;
        S2FrameInfo info{};
        S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wires.back()), plaintext, &info),
                        S2Status::Ok);
        S2_CHECK(plaintext == payload);
        S2_CHECK_EQ(info.sequence, expected_sequences[index]);
    }

    for (const ByteVector& wire : wires) {
        ByteVector plaintext;
        S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(wire), plaintext),
                        S2Status::ReplayWindow);
    }

    ByteVector next_payload = s2_test::asBytes("after-wrap-sequence-2");
    ByteVector next_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                              ByteSpan(next_payload), next_wire),
                    S2Status::Ok);
    ByteVector plaintext;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(next_wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == next_payload);
    UnicastDiagnostics diagnostics{};
    S2_CHECK(pair.receiver->unicastDiagnostics(1, 2, diagnostics));
    S2_CHECK_EQ(diagnostics.rx_newest, static_cast<std::uint8_t>(2));
}

void test_mpan_state_machine_and_mos_resync() {
    MulticastPair pair = MulticastPair::create();
    S2_CHECK_EQ(pair.member->mpanState(1, 7), MpanState::Established);

    MpanInnerState explicit_state = s2_test::testMpanState(0x52);
    S2_CHECK_STATUS(pair.member->beginMpanRenegotiation(1, 7), S2Status::Ok);
    S2_CHECK_EQ(pair.member->mpanState(1, 7), MpanState::Synchronizing);
    MulticastDiagnostics diagnostics{};
    S2_CHECK(pair.member->multicastDiagnostics(1, 7, diagnostics));
    S2_CHECK(diagnostics.mos_pending);
    S2_CHECK_STATUS(pair.member->completeMpanRenegotiation(1, 7, explicit_state,
                                                           SecurityLevel::AccessControl),
                    S2Status::Ok);
    S2_CHECK_EQ(pair.member->mpanState(1, 7), MpanState::Established);
    S2_CHECK_STATUS(pair.member->completeMpanRenegotiation(1, 7, explicit_state,
                                                           SecurityLevel::AccessControl),
                    S2Status::MpanStateInvalid);

    MulticastPair resync_pair = MulticastPair::create();
    ByteVector before_payload = s2_test::asBytes("multicast-before-mos");
    ByteVector before_wire;
    S2_CHECK_STATUS(resync_pair.owner->sealMulticast(
                        7, SecurityLevel::AccessControl, ByteSpan(before_payload), before_wire),
                    S2Status::Ok);
    ByteVector plaintext;
    S2FrameInfo info{};
    S2_CHECK_STATUS(resync_pair.member->openFrame(ByteSpan(before_wire), plaintext, &info),
                    S2Status::Ok);
    S2_CHECK(plaintext == before_payload);
    S2_CHECK_EQ(info.kind, FrameKind::Multicast);
    S2_CHECK_EQ(info.mgrp, static_cast<std::uint8_t>(7));
    S2_CHECK(!info.mos);

    MpanExtensionValue new_mpan;
    new_mpan.group_id = 7;
    new_mpan.inner_state = s2_test::testMpanState(0x61);
    MulticastSealOptions mos_options;
    mos_options.level = SecurityLevel::AccessControl;
    mos_options.mos = true;
    mos_options.new_mpan = new_mpan;

    ByteVector mos_payload = s2_test::asBytes("mos-resynchronization-frame");
    ByteVector mos_wire;
    std::uint8_t mos_sequence = 0;
    S2_CHECK_STATUS(resync_pair.owner->sealMulticast(
                        7, SecurityLevel::AccessControl, ByteSpan(mos_payload), mos_wire,
                        mos_options, &mos_sequence),
                    S2Status::Ok);
    S2_CHECK_EQ(mos_sequence, static_cast<std::uint8_t>(1));

    S2_CHECK_STATUS(resync_pair.member->openFrame(ByteSpan(mos_wire), plaintext, &info),
                    S2Status::Ok);
    S2_CHECK(plaintext == mos_payload);
    S2_CHECK(info.mos);
    S2_CHECK(info.mpan_resynchronized);
    S2_CHECK_EQ(info.mgrp, static_cast<std::uint8_t>(7));
    S2_CHECK(resync_pair.member->multicastDiagnostics(1, 7, diagnostics));
    S2_CHECK_EQ(diagnostics.state, MpanState::Established);
    S2_CHECK(!diagnostics.mos_pending);
    S2_CHECK_EQ(diagnostics.generation, static_cast<std::uint64_t>(2));

    ByteVector after_payload = s2_test::asBytes("multicast-after-mos");
    ByteVector after_wire;
    S2_CHECK_STATUS(resync_pair.owner->sealMulticast(
                        7, SecurityLevel::AccessControl, ByteSpan(after_payload), after_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(resync_pair.member->openFrame(ByteSpan(after_wire), plaintext),
                    S2Status::Ok);
    S2_CHECK(plaintext == after_payload);

    S2_CHECK_STATUS(resync_pair.member->openFrame(ByteSpan(mos_wire), plaintext),
                    S2Status::ReplayWindow);
    S2_CHECK_STATUS(resync_pair.member->openFrame(ByteSpan(before_wire), plaintext),
                    S2Status::ReplayWindow);
}

void test_mos_corrupt_frame_rolls_back_and_original_retries() {
    MulticastPair pair = MulticastPair::create();
    MpanExtensionValue new_mpan;
    new_mpan.group_id = 7;
    new_mpan.inner_state = s2_test::testMpanState(0x62);
    MulticastSealOptions options;
    options.level = SecurityLevel::AccessControl;
    options.mos = true;
    options.new_mpan = new_mpan;

    ByteVector payload = s2_test::asBytes("mos-atomic-rollback");
    ByteVector wire;
    S2_CHECK_STATUS(pair.owner->sealMulticast(7, SecurityLevel::AccessControl,
                                              ByteSpan(payload), wire, options),
                    S2Status::Ok);
    ByteVector bad_wire = s2_test::flipLastCiphertextByte(wire);
    ByteVector plaintext;
    S2_CHECK_STATUS(pair.member->openFrame(ByteSpan(bad_wire), plaintext),
                    S2Status::AuthenticationFailed);

    MulticastDiagnostics diagnostics{};
    S2_CHECK(pair.member->multicastDiagnostics(1, 7, diagnostics));
    S2_CHECK_EQ(diagnostics.state, MpanState::Established);
    S2_CHECK_EQ(diagnostics.generation, static_cast<std::uint64_t>(1));
    S2_CHECK_EQ(diagnostics.rx_newest, static_cast<std::uint8_t>(0));
    S2_CHECK_EQ(diagnostics.rx_bitmap, 0U);

    S2_CHECK_STATUS(pair.member->openFrame(ByteSpan(wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == payload);
    S2_CHECK(pair.member->multicastDiagnostics(1, 7, diagnostics));
    S2_CHECK_EQ(diagnostics.generation, static_cast<std::uint64_t>(2));

    ByteVector next_payload = s2_test::asBytes("after-mos-rollback-retry");
    ByteVector next_wire;
    S2_CHECK_STATUS(pair.owner->sealMulticast(7, SecurityLevel::AccessControl,
                                              ByteSpan(next_payload), next_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(pair.member->openFrame(ByteSpan(next_wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == next_payload);
}

void test_mos_only_notification_requests_renegotiation() {
    MulticastPair pair = MulticastPair::create(SecurityLevel::Authenticated);
    MulticastSealOptions options;
    options.level = SecurityLevel::Authenticated;
    options.mos = true;
    ByteVector payload = s2_test::asBytes("mos-notification");
    ByteVector wire;
    S2_CHECK_STATUS(pair.owner->sealMulticast(7, SecurityLevel::Authenticated,
                                              ByteSpan(payload), wire, options),
                    S2Status::Ok);
    ByteVector plaintext;
    S2FrameInfo info{};
    S2_CHECK_STATUS(pair.member->openFrame(ByteSpan(wire), plaintext, &info),
                    S2Status::MosResyncRequired);
    S2_CHECK(plaintext == payload);
    S2_CHECK(info.mos);
    MulticastDiagnostics diagnostics{};
    S2_CHECK(pair.member->multicastDiagnostics(1, 7, diagnostics));
    S2_CHECK(diagnostics.mos_pending);
    S2_CHECK_STATUS(pair.member->beginMpanRenegotiation(1, 7), S2Status::Ok);
    MpanInnerState replacement = s2_test::testMpanState(0x63);
    S2_CHECK_STATUS(pair.member->completeMpanRenegotiation(
                        1, 7, replacement, SecurityLevel::Authenticated),
                    S2Status::Ok);
}

void test_span_extension_resynchronization() {
    UnicastPair pair = UnicastPair::create();
    ByteVector first_payload = s2_test::asBytes("span-before-resync");
    ByteVector first_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                              ByteSpan(first_payload), first_wire),
                    S2Status::Ok);
    ByteVector plaintext;
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(first_wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == first_payload);

    SpanEntropy replacement_span = s2_test::testSpan(0xA1);
    ByteVector resync_payload = s2_test::asBytes("span-extension-resync");
    ByteVector resync_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicastResync(
                        2, SecurityLevel::AccessControl, replacement_span,
                        ByteSpan(resync_payload), resync_wire),
                    S2Status::Ok);
    S2FrameInfo info{};
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(resync_wire), plaintext, &info),
                    S2Status::Ok);
    S2_CHECK(plaintext == resync_payload);
    S2_CHECK(info.span_resynchronized);

    ByteVector next_payload = s2_test::asBytes("span-after-resync");
    ByteVector next_wire;
    S2_CHECK_STATUS(pair.sender->sealUnicast(2, SecurityLevel::AccessControl,
                                              ByteSpan(next_payload), next_wire),
                    S2Status::Ok);
    S2_CHECK_STATUS(pair.receiver->openFrame(ByteSpan(next_wire), plaintext), S2Status::Ok);
    S2_CHECK(plaintext == next_payload);
}

int main() {
    S2_RUN_TEST(test_sequence_window_wrap_and_replay);
    S2_RUN_TEST(test_unicast_eight_bit_wrap_end_to_end);
    S2_RUN_TEST(test_mpan_state_machine_and_mos_resync);
    S2_RUN_TEST(test_mos_corrupt_frame_rolls_back_and_original_retries);
    S2_RUN_TEST(test_mos_only_notification_requests_renegotiation);
    S2_RUN_TEST(test_span_extension_resynchronization);
    std::cout << "checks=" << s2_test::checkCount()
              << " failures=" << s2_test::failureCount() << '\n';
    return s2_test::failureCount() == 0 ? 0 : 1;
}
