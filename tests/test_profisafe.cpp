#include "profisafe_v26/session.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace profisafe::v26;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition   \
                      << '\n';                                                                   \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                \
    do {                                                                                         \
        auto check_actual = (actual);                                                            \
        auto check_expected = (expected);                                                         \
        ++g_checks;                                                                              \
        if (!(check_actual == check_expected)) {                                                 \
            ++g_failures;                                                                        \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__ << ": " #actual    \
                      << " (" << check_actual << ") != " #expected " (" << check_expected << ")\n"; \
        }                                                                                        \
    } while (0)

FParameterBlock make_parameters(CrcLength length = CrcLength::Crc24,
                                std::uint16_t watchdog_ms = 150) {
    FParameterBlock block;
    block.f_check_i_par = true;
    block.f_sil = SilLevel::Sil3;
    block.f_crc_length = length;
    block.f_crc_seed = true;
    block.f_block_id = 1;
    block.f_par_version = 1;
    block.f_source_add = 1001;
    block.f_dest_add = 2002;
    block.f_wd_time_ms = watchdog_ms;
    block.f_i_par_crc = 0x12345678U;
    block.f_par_crc = calculate_f_par_crc(block);
    return block;
}

std::vector<std::uint8_t> bytes(const std::vector<unsigned char>& values) {
    return std::vector<std::uint8_t>(values.begin(), values.end());
}

struct CycleFrames {
    std::vector<std::uint8_t> host_frame;
    std::vector<std::uint8_t> device_frame;
    AcceptResult device_accept;
    AcceptResult host_accept;
};

CycleFrames run_cycle(SafetyChannel& host,
                      SafetyChannel& device,
                      const std::vector<std::uint8_t>& host_data,
                      const std::vector<std::uint8_t>& device_data,
                      std::uint64_t now_ms,
                      const OutgoingOptions& host_options = {},
                      const OutgoingOptions& device_options = {}) {
    CycleFrames cycle;
    cycle.host_frame = host.build_outgoing(host_data, now_ms, host_options);
    CHECK(!cycle.host_frame.empty());

    cycle.device_accept = device.accept_incoming(cycle.host_frame, now_ms);
    CHECK(cycle.device_accept.accepted);
    CHECK(cycle.device_accept.status.ok());

    cycle.device_frame =
        device.build_outgoing(device_data, now_ms, device_options);
    CHECK(!cycle.device_frame.empty());

    cycle.host_accept = host.accept_incoming(cycle.device_frame, now_ms);
    CHECK(cycle.host_accept.accepted);
    CHECK(cycle.host_accept.status.ok());
    return cycle;
}

void test_crc_primitive_vectors() {
    const std::vector<std::uint8_t> one_byte{0x01U};
    const std::vector<std::uint8_t> ascii_digits{
        '1', '2', '3', '4', '5', '6', '7', '8', '9'};

    // A single 0x01 byte exercises every polynomial tap in the MSB-first
    // shift register and pins the requested generator constants.
    CHECK_EQ(crc16_f_par(one_byte), std::uint16_t{0x4EAB});
    CHECK_EQ(crc24(one_byte), std::uint32_t{0x5D6DCB});
    CHECK_EQ(crc32_f4acfb13(one_byte), std::uint32_t{0xF4ACFB13});

    CHECK_EQ(crc16_f_par(ascii_digits), std::uint16_t{0xCEA5});
    CHECK_EQ(crc24(ascii_digits), std::uint32_t{0x00B0C390U});
    CHECK_EQ(crc24(ascii_digits, 0xFEDCBAU), std::uint32_t{0x007979BDU});
    CHECK_EQ(crc32_f4acfb13(ascii_digits), std::uint32_t{0x6C9F84A8U});

    std::vector<std::uint8_t> data(123);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
    }

    const std::uint32_t crc24_seed = 0x123456U;
    std::uint32_t streamed24 = crc24_update(crc24_seed, data.data(), 40);
    streamed24 = crc24_update(streamed24, data.data() + 40, data.size() - 40);
    CHECK_EQ(streamed24, crc24(data, crc24_seed));

    const std::uint32_t crc32_seed = 0xDEADBEEFU;
    std::uint32_t streamed32 = crc32_update(crc32_seed, data.data(), 71);
    streamed32 = crc32_update(streamed32, data.data() + 71, data.size() - 71);
    CHECK_EQ(streamed32, crc32_f4acfb13(data, crc32_seed));

    const std::vector<std::uint8_t> body = {0x10U, 0x20U, 0x30U, 0x00U};
    const std::uint32_t base = calculate_crc2(body, 0x1234U, 1U, CrcLength::Crc24);
    CHECK(base != calculate_crc2(body, 0x1235U, 1U, CrcLength::Crc24));
    CHECK(base != calculate_crc2(body, 0x1234U, 2U, CrcLength::Crc24));
    CHECK(base != calculate_crc2(body, 0x1234U, 1U, CrcLength::Crc32));
}

void test_parameter_block_codec_and_conflicts() {
    FParameterBlock block = make_parameters();
    const std::vector<std::uint8_t> encoded = encode_parameter_block(block);

    CHECK_EQ(encoded.size(), 14U);
    CHECK_EQ(encoded[0], std::uint8_t{0x72U}); // SIL3 code 2 | CRC24 code 0 | Check_iPar | CRC_Seed | iPar
    CHECK_EQ(encoded[1], std::uint8_t{0x11U}); // Par_Version 1 | Block_ID 1
    CHECK_EQ(encoded[2], std::uint8_t{0x03U}); // Source 1001 big-endian
    CHECK_EQ(encoded[3], std::uint8_t{0xE9U});
    CHECK_EQ(encoded[4], std::uint8_t{0x07U}); // Dest 2002 big-endian
    CHECK_EQ(encoded[5], std::uint8_t{0xD2U});
    CHECK_EQ(encoded[6], std::uint8_t{0x00U}); // WD 150
    CHECK_EQ(encoded[7], std::uint8_t{0x96U});
    CHECK_EQ(encoded[8], std::uint8_t{0x12U}); // F_iPar_CRC
    CHECK_EQ(encoded[9], std::uint8_t{0x34U});
    CHECK_EQ(encoded[10], std::uint8_t{0x56U});
    CHECK_EQ(encoded[11], std::uint8_t{0x78U});

    const std::vector<std::uint8_t> prefix(encoded.begin(), encoded.end() - 2);
    CHECK_EQ(crc16_f_par(prefix), block.f_par_crc);
    CHECK_EQ(calculate_f_par_crc(block), block.f_par_crc);

    DecodedParameterBlock decoded = decode_parameter_block(encoded);
    CHECK(decoded.status.ok());
    CHECK_EQ(decoded.block.f_check_i_par, block.f_check_i_par);
    CHECK_EQ(static_cast<int>(decoded.block.f_sil), static_cast<int>(SilLevel::Sil3));
    CHECK_EQ(static_cast<int>(decoded.block.f_crc_length), static_cast<int>(CrcLength::Crc24));
    CHECK_EQ(decoded.block.f_crc_seed, true);
    CHECK_EQ(decoded.block.f_block_id, 1U);
    CHECK_EQ(decoded.block.f_par_version, 1U);
    CHECK_EQ(decoded.block.f_source_add, 1001U);
    CHECK_EQ(decoded.block.f_dest_add, 2002U);
    CHECK_EQ(decoded.block.f_wd_time_ms, 150U);
    CHECK_EQ(decoded.block.f_i_par_crc, 0x12345678U);
    CHECK_EQ(decoded.block.f_par_crc, block.f_par_crc);

    std::vector<std::uint8_t> tampered_source = encoded;
    tampered_source[2] ^= 0x01U;
    DecodedParameterBlock bad_source = decode_parameter_block(tampered_source);
    CHECK(!bad_source.status.ok());
    CHECK_EQ(static_cast<int>(bad_source.status.code),
             static_cast<int>(ResultCode::ParameterCrcMismatch));

    std::vector<std::uint8_t> tampered_crc = encoded;
    tampered_crc[12] ^= 0xFFU;
    DecodedParameterBlock bad_crc = decode_parameter_block(tampered_crc);
    CHECK(!bad_crc.status.ok());
    CHECK_EQ(static_cast<int>(bad_crc.status.code),
             static_cast<int>(ResultCode::ParameterCrcMismatch));

    FParameterBlock equal_addresses = block;
    equal_addresses.f_dest_add = equal_addresses.f_source_add;
    Status conflict = validate_parameter_block(equal_addresses);
    CHECK(!conflict.ok());
    CHECK_EQ(static_cast<int>(conflict.code),
             static_cast<int>(ResultCode::AddressConflict));

    bool constructor_rejected = false;
    try {
        SafetyChannel invalid_channel(equal_addresses, Role::FHost, 0);
        (void)invalid_channel;
    } catch (const std::invalid_argument&) {
        constructor_rejected = true;
    }
    CHECK(constructor_rejected);

    FParameterBlock bad_par_crc = block;
    bad_par_crc.f_par_crc ^= 0xFFFFU;
    bool par_crc_constructor_rejected = false;
    try {
        SafetyChannel invalid_par_crc(bad_par_crc, Role::FHost, 0);
        (void)invalid_par_crc;
    } catch (const std::invalid_argument&) {
        par_crc_constructor_rejected = true;
    }
    CHECK(par_crc_constructor_rejected);

    FParameterBlock bad_version = block;
    bad_version.f_par_version = 2;
    bad_version.f_par_crc = calculate_f_par_crc(bad_version);
    CHECK(!validate_parameter_block(bad_version).ok());

    AddressRegistry registry;
    CHECK(registry.claim(1001, 2002, "host-a").ok());
    CHECK(registry.claim(1001, 2003, "host-a").ok());
    CHECK(registry.claim(1001, 2002, "host-a").ok());
    CHECK(!registry.claim(1002, 2002, "host-b").ok());
    CHECK(!registry.claim(1001, 2004, "host-b").ok());
    CHECK(!registry.claim(2002, 3000, "host-c").ok());
    CHECK_EQ(registry.claim_count(), 2U);
    registry.release_owner("host-a");
    CHECK_EQ(registry.claim_count(), 0U);
    CHECK(registry.claim(1, 2, "host-d").ok());
}

void test_legal_v26_periodic_cycle_crc24() {
    FParameterBlock parameters = make_parameters(CrcLength::Crc24);
    SafetyChannel host(parameters, Role::FHost, 0);
    SafetyChannel device(parameters, Role::FDevice, 0);

    const std::vector<std::vector<std::uint8_t>> host_data = {
        bytes({0x11}),
        bytes({0x22, 0x33}),
        std::vector<std::uint8_t>(12, 0x5A),
        std::vector<std::uint8_t>(13, 0xA5),
    };
    const std::vector<std::vector<std::uint8_t>> device_data = {
        bytes({0x44}),
        bytes({0x55, 0x66}),
        std::vector<std::uint8_t>(12, 0x0F),
        std::vector<std::uint8_t>(13, 0xF0),
    };

    for (std::size_t cycle = 0; cycle < host_data.size(); ++cycle) {
        const std::uint64_t now = 20U * (cycle + 1U);
        CycleFrames frames = run_cycle(host, device, host_data[cycle],
                                       device_data[cycle], now);

        CHECK_EQ(frames.host_frame.size(), host_data[cycle].size() + 4U);
        CHECK_EQ(frames.device_frame.size(), device_data[cycle].size() + 4U);

        const std::uint8_t host_control =
            frames.host_frame[host_data[cycle].size()];
        const std::uint8_t device_status =
            frames.device_frame[device_data[cycle].size()];
        CHECK_EQ(static_cast<unsigned>((host_control & 0x20U) >> 5),
                 static_cast<unsigned>(cycle & 1U));
        CHECK_EQ(static_cast<unsigned>((device_status & 0x20U) >> 5),
                 static_cast<unsigned>(cycle & 1U));

        SafetyPdu host_pdu;
        SafetyPdu device_pdu;
        CHECK(FrameCodec::decode(frames.host_frame, CrcLength::Crc24, host_pdu).ok());
        CHECK(FrameCodec::decode(frames.device_frame, CrcLength::Crc24, device_pdu).ok());

        const std::uint32_t mnr = static_cast<std::uint32_t>(cycle + 1U);
        CHECK_EQ(host_pdu.crc2,
                 FrameCodec::expected_crc2(host_pdu, parameters.f_par_crc, mnr));
        CHECK_EQ(device_pdu.crc2,
                 FrameCodec::expected_crc2(device_pdu, parameters.f_par_crc, mnr));
        CHECK_EQ(frames.host_accept.mnr, mnr);
        CHECK_EQ(frames.device_accept.mnr, mnr);
        CHECK(!host.fv_activated());
        CHECK(!device.fv_activated());
        CHECK(!host.acknowledgement_required());
        CHECK(!device.acknowledgement_required());
    }

    CHECK_EQ(host.accepted_frame_count(), 4U);
    CHECK_EQ(device.accepted_frame_count(), 4U);
    CHECK_EQ(host.sequence().committed_mnr, 4U);
    CHECK_EQ(device.sequence().committed_mnr, 4U);
    CHECK_EQ(host.sequence().expected_toggle, 0U);
    CHECK_EQ(device.sequence().expected_toggle, 0U);
}

void test_legal_v26_crc32_long_frame() {
    FParameterBlock parameters = make_parameters(CrcLength::Crc32);
    SafetyChannel host(parameters, Role::FHost, 0);
    SafetyChannel device(parameters, Role::FDevice, 0);

    std::vector<std::uint8_t> long_host(123);
    std::vector<std::uint8_t> long_device(123);
    for (std::size_t i = 0; i < 123; ++i) {
        long_host[i] = static_cast<std::uint8_t>(i ^ 0x3C);
        long_device[i] = static_cast<std::uint8_t>(i ^ 0xA5);
    }

    CycleFrames long_cycle =
        run_cycle(host, device, long_host, long_device, 20);
    CHECK_EQ(long_cycle.host_frame.size(), 128U);
    CHECK_EQ(long_cycle.device_frame.size(), 128U);

    SafetyPdu host_pdu;
    SafetyPdu device_pdu;
    CHECK(FrameCodec::decode(long_cycle.host_frame, CrcLength::Crc32, host_pdu).ok());
    CHECK(FrameCodec::decode(long_cycle.device_frame, CrcLength::Crc32, device_pdu).ok());
    CHECK_EQ(host_pdu.crc2,
             FrameCodec::expected_crc2(host_pdu, parameters.f_par_crc, 1U));
    CHECK_EQ(device_pdu.crc2,
             FrameCodec::expected_crc2(device_pdu, parameters.f_par_crc, 1U));
    CHECK(!host.fv_activated());
    CHECK(!device.fv_activated());

    CycleFrames short_cycle = run_cycle(host, device, bytes({0x01}),
                                         bytes({0x02}), 40);
    CHECK_EQ(short_cycle.host_frame.size(), 6U);
    CHECK_EQ(short_cycle.device_frame.size(), 6U);
    CHECK(short_cycle.host_accept.accepted);
    CHECK(short_cycle.device_accept.accepted);
}

void test_hidden_mnr_desynchronization_blocked() {
    FParameterBlock parameters = make_parameters(CrcLength::Crc24);
    SafetyChannel host(parameters, Role::FHost, 0);

    const std::vector<std::uint8_t> data = {0xAAU, 0xBBU};
    const std::uint8_t status_with_expected_toggle_zero = 0x00U;
    const std::vector<std::uint8_t> wrong_mnr_frame = FrameCodec::encode(
        data, status_with_expected_toggle_zero, parameters.f_par_crc,
        0x010203U, CrcLength::Crc24);

    AcceptResult result = host.accept_incoming(wrong_mnr_frame, 10);
    CHECK(!result.status.ok());
    CHECK_EQ(static_cast<int>(result.status.code),
             static_cast<int>(ResultCode::MnrDesync));
    CHECK(!result.accepted);
    CHECK(host.fv_activated());
    CHECK(host.acknowledgement_required());
    CHECK(host.oa_request());
    CHECK_EQ(host.accepted_frame_count(), 0U);
    CHECK_EQ(host.sequence().committed_mnr, 0U);
    CHECK_EQ(host.fault_count(), 1U);

    Status early_ack = host.operator_acknowledge(11);
    CHECK(!early_ack.ok());
    CHECK_EQ(static_cast<int>(early_ack.code),
             static_cast<int>(ResultCode::AcknowledgementNotReady));

    const std::vector<std::uint8_t> rejected_ack_frame =
        host.build_outgoing(bytes({0x09U}), 12);
    SafetyPdu rejected_ack_pdu;
    CHECK(FrameCodec::decode(rejected_ack_frame, CrcLength::Crc24,
                             rejected_ack_pdu)
              .ok());
    CHECK((rejected_ack_pdu.control_status & control_status_bits::kControlOaReq) == 0U);
}

void test_crc24_and_crc32_corruption_blocked() {
    const CrcLength lengths[] = {CrcLength::Crc24, CrcLength::Crc32};
    for (CrcLength length : lengths) {
        FParameterBlock parameters = make_parameters(length);
        const std::vector<std::uint8_t> data = {0x01U, 0x02U, 0x03U, 0x04U};
        const std::vector<std::uint8_t> good = FrameCodec::encode(
            data, 0x00U, parameters.f_par_crc, 1U, length);

        SafetyPdu pdu;
        CHECK(FrameCodec::decode(good, length, pdu).ok());
        CHECK(pdu.crc2 == FrameCodec::expected_crc2(pdu, parameters.f_par_crc, 1U));

        std::vector<std::uint8_t> corrupted_crc = good;
        corrupted_crc.back() ^= 0x80U;
        SafetyChannel crc_channel(parameters, Role::FHost, 0);
        AcceptResult crc_result = crc_channel.accept_incoming(corrupted_crc, 5);
        CHECK(!crc_result.status.ok());
        CHECK(!crc_result.accepted);
        CHECK(crc_channel.fv_activated());
        CHECK(crc_channel.acknowledgement_required());

        std::vector<std::uint8_t> corrupted_data = good;
        corrupted_data[0] ^= 0x01U;
        SafetyChannel data_channel(parameters, Role::FHost, 0);
        AcceptResult data_result = data_channel.accept_incoming(corrupted_data, 6);
        CHECK(!data_result.status.ok());
        CHECK(!data_result.accepted);
        CHECK(data_channel.fv_activated());

        // A frame sealed with a different F_Par_CRC seed must not validate.
        FParameterBlock other_parameters = parameters;
        other_parameters.f_source_add = 1002;
        other_parameters.f_par_crc = calculate_f_par_crc(other_parameters);
        const std::vector<std::uint8_t> wrong_seed_frame = FrameCodec::encode(
            data, 0x00U, other_parameters.f_par_crc, 1U, length);
        SafetyChannel seed_channel(parameters, Role::FHost, 0);
        AcceptResult seed_result = seed_channel.accept_incoming(wrong_seed_frame, 7);
        CHECK(!seed_result.status.ok());
        CHECK(seed_channel.fv_activated());
    }
}

void test_toggle_freeze_replay_and_explicit_recovery() {
    FParameterBlock parameters = make_parameters(CrcLength::Crc24);
    SafetyChannel host(parameters, Role::FHost, 0);
    SafetyChannel device(parameters, Role::FDevice, 0);

    const std::vector<std::uint8_t> host_data = {0x10U};
    const std::vector<std::uint8_t> device_data = {0x20U};
    CycleFrames first = run_cycle(host, device, host_data, device_data, 20);
    CHECK(first.host_accept.accepted);
    CHECK_EQ(host.sequence().expected_toggle, 1U);

    AcceptResult replay = host.accept_incoming(first.device_frame, 40);
    CHECK(!replay.status.ok());
    CHECK_EQ(static_cast<int>(replay.status.code),
             static_cast<int>(ResultCode::ReplayToggleFrozen));
    CHECK(host.fv_activated());
    CHECK(host.acknowledgement_required());

    const std::uint32_t recovery_mnr = host.sequence().next_mnr();
    CHECK_EQ(recovery_mnr, 2U);
    const std::vector<std::uint8_t> recovery_frame = FrameCodec::encode(
        bytes({0x30U}), control_status_bits::kStatusToggleD,
        parameters.f_par_crc, recovery_mnr, CrcLength::Crc24);
    AcceptResult recovery = host.accept_incoming(recovery_frame, 50);
    CHECK(recovery.accepted);
    CHECK(recovery.status.ok());
    CHECK(host.communication_restored());
    CHECK(host.fv_activated());
    CHECK(host.acknowledgement_required());

    Status ack = host.operator_acknowledge(60);
    CHECK(ack.ok());
    CHECK(!host.fv_activated());
    CHECK(!host.acknowledgement_required());
    CHECK(!host.oa_request());

    const std::vector<std::uint8_t> normal_after_ack = FrameCodec::encode(
        bytes({0x40U}), 0x00U, parameters.f_par_crc,
        host.sequence().next_mnr(), CrcLength::Crc24);
    AcceptResult normal = host.accept_incoming(normal_after_ack, 80);
    CHECK(normal.accepted);
    CHECK(normal.status.ok());
    CHECK(!host.fv_activated());
    CHECK(!host.acknowledgement_required());
}

void test_watchdog_timeout_enters_fv_and_ack_recovers() {
    FParameterBlock parameters = make_parameters(CrcLength::Crc24, 100);
    SafetyChannel host(parameters, Role::FHost, 0);

    const std::vector<std::uint8_t> first_frame = FrameCodec::encode(
        bytes({0x01U}), 0x00U, parameters.f_par_crc, 1U, CrcLength::Crc24);
    AcceptResult first = host.accept_incoming(first_frame, 0);
    CHECK(first.accepted);
    CHECK(!host.fv_activated());

    Status timeout = host.tick(101);
    CHECK(!timeout.ok());
    CHECK_EQ(static_cast<int>(timeout.code),
             static_cast<int>(ResultCode::WatchdogTimeout));
    CHECK(host.fv_activated());
    CHECK(host.wd_timeout_latched());
    CHECK(host.acknowledgement_required());

    const std::vector<std::uint8_t> recovery_frame = FrameCodec::encode(
        bytes({0x02U}), control_status_bits::kStatusToggleD,
        parameters.f_par_crc, 2U, CrcLength::Crc24);
    AcceptResult recovery = host.accept_incoming(recovery_frame, 200);
    CHECK(recovery.accepted);
    CHECK(host.communication_restored());
    CHECK(host.fv_activated());

    Status ack = host.operator_acknowledge(201);
    CHECK(ack.ok());
    CHECK(!host.fv_activated());
    CHECK(!host.acknowledgement_required());
    CHECK(!host.wd_timeout_latched());
}

void test_operator_ack_wire_handshake_across_peers() {
    FParameterBlock parameters = make_parameters(CrcLength::Crc24);
    SafetyChannel host(parameters, Role::FHost, 0);
    SafetyChannel device(parameters, Role::FDevice, 0);

    CycleFrames cycle_one =
        run_cycle(host, device, bytes({0x10U}), bytes({0x20U}), 20);
    CHECK(cycle_one.host_accept.accepted);

    std::vector<std::uint8_t> corrupted_host_frame = cycle_one.host_frame;
    corrupted_host_frame[0] ^= 0x01U;
    AcceptResult device_fault = device.accept_incoming(corrupted_host_frame, 30);
    CHECK(!device_fault.status.ok());
    CHECK(device.fv_activated());
    CHECK(device.acknowledgement_required());

    std::vector<std::uint8_t> host_cycle_two =
        host.build_outgoing(bytes({0x11U}), 40);
    AcceptResult device_recovery = device.accept_incoming(host_cycle_two, 40);
    CHECK(device_recovery.accepted);
    CHECK(device.communication_restored());

    std::vector<std::uint8_t> device_cycle_two =
        device.build_outgoing(bytes({0x21U}), 40);
    AcceptResult host_cycle_two_result = host.accept_incoming(device_cycle_two, 40);
    CHECK(host_cycle_two_result.accepted);
    CHECK(host.communication_restored());

    CHECK(host.operator_acknowledge(50).ok());
    std::vector<std::uint8_t> host_ack_frame =
        host.build_outgoing(bytes({0x12U}), 60);
    const std::uint8_t ack_control = host_ack_frame[1];
    CHECK((ack_control & control_status_bits::kControlOaReq) != 0U);

    AcceptResult device_ack = device.accept_incoming(host_ack_frame, 60);
    CHECK(device_ack.accepted);
    CHECK(!device.fv_activated());
    CHECK(!device.acknowledgement_required());

    std::vector<std::uint8_t> device_cycle_three =
        device.build_outgoing(bytes({0x22U}), 60);
    AcceptResult host_cycle_three = host.accept_incoming(device_cycle_three, 60);
    CHECK(host_cycle_three.accepted);
    CHECK(!host.fv_activated());
    CHECK(!device.fv_activated());
}

void test_frame_length_and_bit_decode() {
    SafetyPdu decoded;
    CHECK(!FrameCodec::decode(std::vector<std::uint8_t>{0, 0, 0, 0},
                              CrcLength::Crc24, decoded).ok());

    std::vector<std::uint8_t> too_long(128, 0U);
    CHECK(!FrameCodec::decode(too_long, CrcLength::Crc24, decoded).ok());

    CHECK(FrameCodec::encode(std::vector<std::uint8_t>{}, 0U, 1U, 1U,
                             CrcLength::Crc24)
              .empty());
    CHECK(FrameCodec::encode(std::vector<std::uint8_t>(124, 0U), 0U, 1U, 1U,
                             CrcLength::Crc24)
              .empty());

    const std::vector<std::uint8_t> short_frame =
        FrameCodec::encode(bytes({0x01U}), 0U, 1U, 1U, CrcLength::Crc24);
    CHECK_EQ(short_frame.size(), 5U);
    CHECK(FrameCodec::decode(short_frame, CrcLength::Crc24, decoded).ok());
    CHECK_EQ(decoded.process_data.size(), 1U);

    const std::vector<std::uint8_t> long_frame = FrameCodec::encode(
        std::vector<std::uint8_t>(123, 0x77U), 0U, 1U, 1U, CrcLength::Crc32);
    CHECK_EQ(long_frame.size(), 128U);
    CHECK(FrameCodec::decode(long_frame, CrcLength::Crc32, decoded).ok());
    CHECK_EQ(decoded.process_data.size(), 123U);

    const ControlByte control = FrameCodec::parse_control_byte(0x32U);
    CHECK(control.toggle_h);
    CHECK(control.activate_fv);
    CHECK(control.oa_req);
    CHECK(!control.i_par_en);

    const StatusByte status = FrameCodec::parse_status_byte(0x78U);
    CHECK(status.cons_nr_r);
    CHECK(status.toggle_d);
    CHECK(status.fv_activated);
    CHECK(status.wd_timeout);
    CHECK(!status.ce_crc);
}

} // namespace

int main() {
    struct TestEntry {
        const char* name;
        void (*function)();
    };

    const TestEntry tests[] = {
        {"crc16/0x4EAB and crc24/0x5D6DCB crc32/0xF4ACFB13 vectors",
         test_crc_primitive_vectors},
        {"F-Parameter encoding, F_Par_CRC and address conflict",
         test_parameter_block_codec_and_conflicts},
        {"legal V2.6 periodic CRC-24 interaction",
         test_legal_v26_periodic_cycle_crc24},
        {"legal V2.6 CRC-32 123-byte process data",
         test_legal_v26_crc32_long_frame},
        {"hidden 24-bit MNR desynchronization",
         test_hidden_mnr_desynchronization_blocked},
        {"CRC-24 and CRC-32 corruption blocking",
         test_crc24_and_crc32_corruption_blocked},
        {"Toggle freeze replay and explicit OA recovery",
         test_toggle_freeze_replay_and_explicit_recovery},
        {"watchdog timeout enters FV protection",
         test_watchdog_timeout_enters_fv_and_ack_recovers},
        {"OA_C wire acknowledgement handshake",
         test_operator_ack_wire_handshake_across_peers},
        {"PDU length limits and control/status bit decoding",
         test_frame_length_and_bit_decode},
    };

    int failed_tests = 0;
    for (const TestEntry& test : tests) {
        const int checks_before = g_checks;
        const int failures_before = g_failures;
        std::cout << "[RUN] " << test.name << '\n';
        test.function();
        const int test_failures = g_failures - failures_before;
        if (test_failures != 0) {
            ++failed_tests;
            std::cerr << "[FAIL] " << test.name << " (" << test_failures
                      << " failed checks)\n";
        } else {
            std::cout << "[PASS] " << test.name << " ("
                      << (g_checks - checks_before) << " checks)\n";
        }
    }

    std::cout << "\nPROFIsafe V2.6 tests: " << (g_checks - g_failures) << '/'
              << g_checks << " checks passed; " << failed_tests << " test(s) failed\n";
    return g_failures == 0 ? 0 : 1;
}
