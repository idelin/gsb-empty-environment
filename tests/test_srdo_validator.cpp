#include "srdo_guard/srdo_validator.hpp"

#include <exception>
#include <iostream>
#include <vector>

using namespace srdo_guard;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

void recordCheck(bool condition,
                 const char* expression,
                 const char* file,
                 int line) {
  ++g_check_count;
  if (!condition) {
    ++g_failure_count;
    std::cerr << "CHECK failed: " << expression << " at " << file << ':' << line
              << '\n';
  }
}

#define CHECK(expression) \
  recordCheck(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

ChannelConfig makeConfig(std::uint8_t channel_number = 1,
                         std::uint16_t cob_id1 = 0x0101U,
                         std::uint8_t expected_dlc = 4,
                         std::uint16_t sct_ms = 100U,
                         std::uint8_t srvt_ms = 10U) {
  ChannelConfig config = makeStandardChannel(
      channel_number, Direction::Receive, expected_dlc,
      makeByteMapping(0x2001U, 1U, expected_dlc), sct_ms, srvt_ms);
  config.cob_id1 = cob_id1;
  config.cob_id2 = static_cast<std::uint16_t>(cob_id1 + 1U);
  return config;
}

Frame makeFrame(std::uint32_t cob_id,
                std::uint64_t timestamp_us,
                const std::vector<std::uint8_t>& payload) {
  Frame frame{};
  frame.cob_id = cob_id;
  frame.timestamp_us = timestamp_us;
  frame.dlc = static_cast<std::uint8_t>(payload.size());
  for (std::size_t index = 0; index < payload.size() && index < 8U; ++index) {
    frame.data[index] = payload[index];
  }
  return frame;
}

std::vector<std::uint8_t> complementPayload(
    const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> result;
  result.reserve(payload.size());
  for (std::uint8_t byte : payload) {
    result.push_back(static_cast<std::uint8_t>(byte ^ 0xFFU));
  }
  return result;
}

bool outputMatchesPayload(const PairOutput& output,
                          const std::vector<std::uint8_t>& payload) {
  if (output.dlc != payload.size()) {
    return false;
  }
  for (std::size_t index = 0; index < payload.size(); ++index) {
    if (output.primary_data[index] != payload[index]) {
      return false;
    }
  }
  return true;
}

ActivationReport activateSingle(SrdoGuard& guard,
                                const ChannelConfig& config,
                                std::uint8_t config_valid_flag = kConfigValidMagic) {
  SignatureBlock block;
  block.config_valid_13fe = config_valid_flag;
  block.signatures_13ff.push_back(calculateChannelSignature(config));
  return guard.activateAll(block);
}

void testCrcAndConfigurationSignature() {
  const char* digits = "123456789";
  CHECK(crc16CcittFalse(reinterpret_cast<const std::uint8_t*>(digits), 9U) ==
        0x29B1U);
  CHECK(crc16CcittFalse(std::vector<std::uint8_t>{}) == 0xFFFFU);

  ChannelConfig config = makeConfig();
  const std::uint16_t signature = calculateChannelSignature(config);
  CHECK(verifyChannelSignature(config, signature));
  CHECK(calculateChannelSignature(config, ByteOrder::BigEndian) != signature);

  ChannelConfig changed_timing = config;
  changed_timing.sct_ms = 101U;
  CHECK(calculateChannelSignature(changed_timing) != signature);

  ChannelConfig changed_direction = config;
  changed_direction.direction = Direction::Transmit;
  CHECK(calculateChannelSignature(changed_direction) != signature);

  ChannelConfig second_table_channel = makeConfig(2U, 0x0103U, 1U);
  const std::uint16_t table_signature =
      calculateTableSignature({config, second_table_channel});
  CHECK(table_signature != calculateTableSignature({config}));
  ChannelConfig changed_table_channel = second_table_channel;
  changed_table_channel.srvt_ms = 5U;
  CHECK(calculateTableSignature({config, changed_table_channel}) !=
        table_signature);

  CHECK(isValidSrdoCobPair(0x0101U, 0x0102U));
  CHECK(isValidSrdoCobPair(0x017FU, 0x0180U));
  CHECK(!isValidSrdoCobPair(0x0100U, 0x0101U));
  CHECK(!isValidSrdoCobPair(0x0102U, 0x0103U));
  CHECK(!isValidSrdoCobPair(0x017FU, 0x0181U));

  ChannelConfig last_channel = makeStandardChannel(
      64U, Direction::Receive, 1U, makeByteMapping(0x2001U, 1U, 1U));
  CHECK(validateChannelConfig(last_channel));
  CHECK(last_channel.communication_index == 0x1340U);
  CHECK(last_channel.mapping_index == 0x13C0U);
  CHECK(last_channel.cob_id1 == 0x017FU);
  CHECK(last_channel.cob_id2 == 0x0180U);
}

void testNormalPairAndInclusiveBoundaries() {
  const ChannelConfig config = makeConfig(1U, 0x0101U, 4U, 100U, 10U);
  SrdoGuard guard({config});
  CHECK(activateSingle(guard, config).allActivated());
  CHECK(guard.runtime(0).status == ChannelStatus::Idle);

  const std::vector<std::uint8_t> first_payload = {0x10U, 0x20U, 0x30U, 0x40U};
  FrameReport primary = guard.processFrame(
      makeFrame(config.cob_id1, 0U, first_payload));
  CHECK(primary.kind == FrameKind::PrimaryAccepted);
  CHECK(primary.channel_index == 0U);
  CHECK(guard.runtime(0).status == ChannelStatus::WaitingSecondary);

  const std::vector<std::uint8_t> first_inverted =
      complementPayload(first_payload);
  FrameReport secondary = guard.processFrame(
      makeFrame(config.cob_id2, 10000U, first_inverted));
  CHECK(secondary.kind == FrameKind::PairVerified);
  CHECK(secondary.output.has_value());
  CHECK(secondary.output->pair_sequence == 1U);
  CHECK(secondary.output->validated_at_us == 10000U);
  CHECK(outputMatchesPayload(*secondary.output, first_payload));
  CHECK(guard.runtime(0).successful_pairs == 1U);
  CHECK(guard.latestOutput(0).has_value());

  const std::vector<std::uint8_t> second_payload = {0x01U, 0x02U, 0x03U, 0x04U};
  FrameReport second_primary = guard.processFrame(
      makeFrame(config.cob_id1, 100000U, second_payload));
  CHECK(second_primary.kind == FrameKind::PrimaryAccepted);

  FrameReport second_secondary = guard.processFrame(
      makeFrame(config.cob_id2, 110000U, complementPayload(second_payload)));
  CHECK(second_secondary.kind == FrameKind::PairVerified);
  CHECK(second_secondary.output->pair_sequence == 2U);
  CHECK(outputMatchesPayload(*second_secondary.output, second_payload));

  FrameReport unknown = guard.processFrame(makeFrame(0x07FFU, 120000U, {0x01U}));
  CHECK(unknown.kind == FrameKind::Ignored);
  CHECK(guard.runtime(0).status == ChannelStatus::Idle);
}

void testSingleBitInversionTamperLatchesAndRecovers() {
  const ChannelConfig config = makeConfig();
  SrdoGuard guard({config});
  CHECK(activateSingle(guard, config).allActivated());

  const std::vector<std::uint8_t> primary_payload = {
      0x00U, 0xFFU, 0x5AU, 0xA5U};
  CHECK(guard.processFrame(makeFrame(config.cob_id1, 0U, primary_payload)).kind ==
        FrameKind::PrimaryAccepted);

  std::vector<std::uint8_t> tampered_secondary =
      complementPayload(primary_payload);
  tampered_secondary[0] = static_cast<std::uint8_t>(tampered_secondary[0] ^ 0x01U);

  FrameReport attack = guard.processFrame(
      makeFrame(config.cob_id2, 1000U, tampered_secondary));
  CHECK(attack.kind == FrameKind::Rejected);
  CHECK(attack.fault == FaultCode::InversionMismatch);
  CHECK(!attack.output.has_value());
  CHECK(guard.runtime(0).status == ChannelStatus::SafeFault);
  CHECK(guard.runtime(0).fault == FaultCode::InversionMismatch);
  CHECK(guard.runtime(0).fault_count == 1U);
  CHECK(!guard.latestOutput(0).has_value());

  FrameReport subsequent = guard.processFrame(
      makeFrame(config.cob_id1, 2000U, primary_payload));
  CHECK(subsequent.kind == FrameKind::Rejected);
  CHECK(subsequent.fault == FaultCode::InversionMismatch);

  guard.resetChannel(0);
  CHECK(guard.runtime(0).activated);
  CHECK(guard.runtime(0).status == ChannelStatus::Idle);

  const std::vector<std::uint8_t> recovery_payload = {
      0x11U, 0x22U, 0x33U, 0x44U};
  CHECK(guard.processFrame(makeFrame(config.cob_id1, 0U, recovery_payload)).kind ==
        FrameKind::PrimaryAccepted);
  FrameReport recovery = guard.processFrame(
      makeFrame(config.cob_id2, 1000U, complementPayload(recovery_payload)));
  CHECK(recovery.kind == FrameKind::PairVerified);
  CHECK(outputMatchesPayload(*recovery.output, recovery_payload));
}

void testDlcMismatch() {
  const ChannelConfig config = makeConfig(1U, 0x0101U, 4U);

  SrdoGuard primary_guard({config});
  CHECK(activateSingle(primary_guard, config).allActivated());
  FrameReport short_primary = primary_guard.processFrame(
      makeFrame(config.cob_id1, 0U, {0x01U, 0x02U, 0x03U}));
  CHECK(short_primary.kind == FrameKind::Rejected);
  CHECK(short_primary.fault == FaultCode::DlcMismatch);
  CHECK(primary_guard.runtime(0).status == ChannelStatus::SafeFault);

  SrdoGuard secondary_guard({config});
  CHECK(activateSingle(secondary_guard, config).allActivated());
  const std::vector<std::uint8_t> payload = {0x01U, 0x02U, 0x03U, 0x04U};
  CHECK(secondary_guard.processFrame(
      makeFrame(config.cob_id1, 0U, payload)).kind == FrameKind::PrimaryAccepted);
  FrameReport short_secondary = secondary_guard.processFrame(
      makeFrame(config.cob_id2, 1000U, {0xFEU, 0xFDU, 0xFCU}));
  CHECK(short_secondary.kind == FrameKind::Rejected);
  CHECK(short_secondary.fault == FaultCode::DlcMismatch);

  SrdoGuard overlong_guard({config});
  CHECK(activateSingle(overlong_guard, config).allActivated());
  Frame overlong_frame = makeFrame(config.cob_id1, 0U,
                                   std::vector<std::uint8_t>(8U, 0x01U));
  overlong_frame.dlc = 9U;
  FrameReport overlong = overlong_guard.processFrame(overlong_frame);
  CHECK(overlong.kind == FrameKind::Rejected);
  CHECK(overlong.fault == FaultCode::DlcMismatch);
}

void testSrvtTimeoutInjectionAndPoll() {
  const ChannelConfig config = makeConfig(1U, 0x0101U, 1U, 100U, 5U);
  const std::vector<std::uint8_t> payload = {0xAAU};

  SrdoGuard late_frame_guard({config});
  CHECK(activateSingle(late_frame_guard, config).allActivated());
  CHECK(late_frame_guard.processFrame(
      makeFrame(config.cob_id1, 0U, payload)).kind == FrameKind::PrimaryAccepted);
  FrameReport late_secondary = late_frame_guard.processFrame(
      makeFrame(config.cob_id2, 5001U, complementPayload(payload)));
  CHECK(late_secondary.kind == FrameKind::Rejected);
  CHECK(late_secondary.fault == FaultCode::SrvtTimeout);
  CHECK(late_frame_guard.runtime(0).fault == FaultCode::SrvtTimeout);

  SrdoGuard poll_guard({config});
  CHECK(activateSingle(poll_guard, config).allActivated());
  CHECK(poll_guard.processFrame(
      makeFrame(config.cob_id1, 1000U, payload)).kind == FrameKind::PrimaryAccepted);
  CHECK(poll_guard.checkTimeouts(6000U).empty());
  CHECK(poll_guard.runtime(0).status == ChannelStatus::WaitingSecondary);

  std::vector<TimeoutEvent> events = poll_guard.checkTimeouts(6001U);
  CHECK(events.size() == 1U);
  CHECK(events[0].channel_index == 0U);
  CHECK(events[0].fault == FaultCode::SrvtTimeout);
  CHECK(poll_guard.runtime(0).status == ChannelStatus::SafeFault);
}

void testOrphanSecondaryAttack() {
  const ChannelConfig config = makeConfig();
  SrdoGuard guard({config});
  CHECK(activateSingle(guard, config).allActivated());

  FrameReport orphan = guard.processFrame(makeFrame(
      config.cob_id2, 0U, {0xFFU, 0xFDU, 0xFCU, 0xFBU}));
  CHECK(orphan.kind == FrameKind::Rejected);
  CHECK(orphan.channel_index == 0U);
  CHECK(orphan.fault == FaultCode::OrphanSecondary);
  CHECK(!orphan.output.has_value());
  CHECK(guard.runtime(0).status == ChannelStatus::SafeFault);
}

void testDuplicatePrimaryBeforePairCompletion() {
  const ChannelConfig config = makeConfig();
  SrdoGuard guard({config});
  CHECK(activateSingle(guard, config).allActivated());
  const std::vector<std::uint8_t> payload = {0x01U, 0x02U, 0x03U, 0x04U};

  CHECK(guard.processFrame(
      makeFrame(config.cob_id1, 0U, payload)).kind == FrameKind::PrimaryAccepted);
  FrameReport duplicate = guard.processFrame(
      makeFrame(config.cob_id1, 1000U, payload));
  CHECK(duplicate.kind == FrameKind::Rejected);
  CHECK(duplicate.fault == FaultCode::DuplicatePrimary);
  CHECK(guard.runtime(0).status == ChannelStatus::SafeFault);
}

void testSctExpiryAndTimestampGuard() {
  const ChannelConfig config = makeConfig(1U, 0x0101U, 1U, 100U, 10U);
  const std::vector<std::uint8_t> payload = {0xAAU};

  SrdoGuard frame_guard({config});
  CHECK(activateSingle(frame_guard, config).allActivated());
  CHECK(frame_guard.processFrame(
      makeFrame(config.cob_id1, 0U, payload)).kind == FrameKind::PrimaryAccepted);
  CHECK(frame_guard.processFrame(
      makeFrame(config.cob_id2, 1000U, complementPayload(payload))).kind ==
        FrameKind::PairVerified);

  FrameReport late_cycle = frame_guard.processFrame(
      makeFrame(config.cob_id1, 100001U, payload));
  CHECK(late_cycle.kind == FrameKind::Rejected);
  CHECK(late_cycle.fault == FaultCode::SctExpired);

  SrdoGuard poll_guard({config});
  CHECK(activateSingle(poll_guard, config).allActivated());
  CHECK(poll_guard.processFrame(
      makeFrame(config.cob_id1, 0U, payload)).kind == FrameKind::PrimaryAccepted);
  CHECK(poll_guard.processFrame(
      makeFrame(config.cob_id2, 1000U, complementPayload(payload))).kind ==
        FrameKind::PairVerified);
  CHECK(poll_guard.checkTimeouts(100000U).empty());
  std::vector<TimeoutEvent> events = poll_guard.checkTimeouts(100001U);
  CHECK(events.size() == 1U);
  CHECK(events[0].fault == FaultCode::SctExpired);

  SrdoGuard completion_guard({config});
  CHECK(activateSingle(completion_guard, config).allActivated());
  const std::vector<std::uint8_t> first = {0x11U};
  CHECK(completion_guard.processFrame(
      makeFrame(config.cob_id1, 0U, first)).kind == FrameKind::PrimaryAccepted);
  CHECK(completion_guard.processFrame(
      makeFrame(config.cob_id2, 0U, complementPayload(first))).kind ==
        FrameKind::PairVerified);
  const std::vector<std::uint8_t> second = {0x22U};
  CHECK(completion_guard.processFrame(
      makeFrame(config.cob_id1, 100000U, second)).kind == FrameKind::PrimaryAccepted);
  FrameReport completed_late = completion_guard.processFrame(
      makeFrame(config.cob_id2, 110000U, complementPayload(second)));
  CHECK(completed_late.kind == FrameKind::Rejected);
  CHECK(completed_late.fault == FaultCode::SctExpired);

  SrdoGuard regression_guard({config});
  CHECK(activateSingle(regression_guard, config).allActivated());
  CHECK(regression_guard.processFrame(
      makeFrame(config.cob_id1, 10000U, payload)).kind ==
        FrameKind::PrimaryAccepted);
  CHECK(regression_guard.processFrame(
      makeFrame(config.cob_id2, 20000U, complementPayload(payload))).kind ==
        FrameKind::PairVerified);
  FrameReport regressed_primary = regression_guard.processFrame(
      makeFrame(config.cob_id1, 15000U, payload));
  CHECK(regressed_primary.kind == FrameKind::Rejected);
  CHECK(regressed_primary.fault == FaultCode::TimestampRegression);

  SrdoGuard pair_regression_guard({config});
  CHECK(activateSingle(pair_regression_guard, config).allActivated());
  CHECK(pair_regression_guard.processFrame(
      makeFrame(config.cob_id1, 10000U, payload)).kind ==
        FrameKind::PrimaryAccepted);
  FrameReport regressed_secondary = pair_regression_guard.processFrame(
      makeFrame(config.cob_id2, 9999U, complementPayload(payload)));
  CHECK(regressed_secondary.kind == FrameKind::Rejected);
  CHECK(regressed_secondary.fault == FaultCode::TimestampRegression);
}

void testConfigurationCrcMismatchBlocksActivation() {
  const ChannelConfig low = makeConfig(1U, 0x0101U, 2U);
  const ChannelConfig high = makeConfig(2U, 0x0103U, 1U);
  SrdoGuard guard({low, high});

  SignatureBlock block;
  block.signatures_13ff = {calculateChannelSignature(low), 0x0000U};
  ActivationReport report = guard.activateAll(block);
  CHECK(report.config_valid_flag_ok);
  CHECK(report.signature_block_complete);
  CHECK(!report.allActivated());
  CHECK(report.channels[0].activated);
  CHECK(!report.channels[1].activated);
  CHECK(report.channels[1].calculated_signature ==
        calculateChannelSignature(high));
  CHECK(report.channels[1].fault == FaultCode::SignatureMismatch);
  CHECK(guard.runtime(1).status == ChannelStatus::SafeFault);

  FrameReport blocked_high = guard.processFrame(
      makeFrame(high.cob_id1, 0U, {0x01U}));
  CHECK(blocked_high.kind == FrameKind::Rejected);
  CHECK(blocked_high.fault == FaultCode::SignatureMismatch);

  const std::vector<std::uint8_t> low_payload = {0x01U, 0x02U};
  CHECK(guard.processFrame(
      makeFrame(low.cob_id1, 0U, low_payload)).kind == FrameKind::PrimaryAccepted);
  FrameReport low_pair = guard.processFrame(
      makeFrame(low.cob_id2, 1000U, complementPayload(low_payload)));
  CHECK(low_pair.kind == FrameKind::PairVerified);
  CHECK(low_pair.channel_index == 0U);

  SrdoGuard magic_guard({low});
  ActivationReport magic_report = activateSingle(magic_guard, low, 0x00U);
  CHECK(!magic_report.config_valid_flag_ok);
  CHECK(magic_report.channels[0].fault == FaultCode::SignatureBlockInvalid);
  CHECK(magic_guard.runtime(0).status == ChannelStatus::SafeFault);

  SrdoGuard missing_guard({low});
  SignatureBlock missing_block;
  missing_block.signatures_13ff.clear();
  ActivationReport missing_report = missing_guard.activateAll(missing_block);
  CHECK(!missing_report.signature_block_complete);
  CHECK(missing_report.channels[0].fault == FaultCode::SignatureBlockInvalid);

  ChannelConfig downloaded = makeConfig();
  const std::uint16_t original_signature = calculateChannelSignature(downloaded);
  downloaded.sct_ms = 101U;
  SrdoGuard tampered_guard({downloaded});
  ActivationResult tampered_result =
      tampered_guard.activateChannel(0U, original_signature);
  CHECK(!tampered_result.activated);
  CHECK(tampered_result.fault == FaultCode::SignatureMismatch);
}

void testInvalidConfigurationTable() {
  ChannelConfig even_primary = makeConfig();
  even_primary.cob_id1 = 0x0102U;
  even_primary.cob_id2 = 0x0103U;
  CHECK(!validateChannelConfig(even_primary));

  ChannelConfig above_range = makeConfig();
  above_range.cob_id1 = 0x017FU;
  above_range.cob_id2 = 0x0181U;
  CHECK(!validateChannelConfig(above_range));

  ChannelConfig bad_dlc = makeConfig();
  bad_dlc.expected_dlc = 9U;
  CHECK(!validateChannelConfig(bad_dlc));

  ChannelConfig zero_srvt = makeConfig();
  zero_srvt.srvt_ms = 0U;
  CHECK(!validateChannelConfig(zero_srvt));

  ChannelConfig mapping_mismatch = makeConfig(1U, 0x0101U, 2U);
  mapping_mismatch.mapping = makeByteMapping(0x2001U, 1U, 1U);
  CHECK(!validateChannelConfig(mapping_mismatch));

  const ChannelConfig duplicate_cob = makeConfig(2U, 0x0101U, 1U);
  std::vector<std::string> table_errors =
      validateConfigurationTable({makeConfig(1U, 0x0101U, 1U), duplicate_cob});
  CHECK(!table_errors.empty());

  std::vector<std::string> valid_table_errors = validateConfigurationTable(
      {makeConfig(1U, 0x0101U, 1U), makeConfig(2U, 0x0103U, 1U),
       makeStandardChannel(64U, Direction::Receive, 2U,
                            makeByteMapping(0x2003U, 1U, 2U))});
  CHECK(valid_table_errors.empty());
}

void testMultiChannelBoundaryRouting() {
  const ChannelConfig low = makeStandardChannel(
      1U, Direction::Receive, 1U, makeByteMapping(0x2001U, 1U, 1U), 100U, 10U);
  const ChannelConfig high = makeStandardChannel(
      64U, Direction::Receive, 2U, makeByteMapping(0x2002U, 1U, 2U), 100U, 10U);

  SrdoGuard guard({low, high});
  SignatureBlock block;
  block.signatures_13ff = {calculateChannelSignature(low),
                           calculateChannelSignature(high)};
  CHECK(guard.activateAll(block).allActivated());

  const std::vector<std::uint8_t> low_payload = {0x11U};
  CHECK(guard.processFrame(
      makeFrame(low.cob_id1, 0U, low_payload)).kind == FrameKind::PrimaryAccepted);
  FrameReport low_verified = guard.processFrame(
      makeFrame(low.cob_id2, 1000U, complementPayload(low_payload)));
  CHECK(low_verified.kind == FrameKind::PairVerified);
  CHECK(low_verified.channel_index == 0U);
  CHECK(low_verified.output->primary_data[0] == 0x11U);

  const std::vector<std::uint8_t> high_payload = {0x22U, 0x33U};
  CHECK(guard.processFrame(
      makeFrame(high.cob_id1, 2000U, high_payload)).kind == FrameKind::PrimaryAccepted);
  FrameReport high_verified = guard.processFrame(
      makeFrame(high.cob_id2, 3000U, complementPayload(high_payload)));
  CHECK(high_verified.kind == FrameKind::PairVerified);
  CHECK(high_verified.channel_index == 1U);
  CHECK(high_verified.output->primary_data[0] == 0x22U);
  CHECK(high_verified.output->primary_data[1] == 0x33U);
}

}  // namespace

int main() {
  struct TestCase {
    const char* name;
    void (*function)();
  };

  const TestCase test_cases[] = {
      {"crc_and_configuration_signature", testCrcAndConfigurationSignature},
      {"normal_pair_and_inclusive_boundaries",
       testNormalPairAndInclusiveBoundaries},
      {"single_bit_inversion_tamper",
       testSingleBitInversionTamperLatchesAndRecovers},
      {"dlc_mismatch", testDlcMismatch},
      {"srvt_timeout_injection", testSrvtTimeoutInjectionAndPoll},
      {"orphan_secondary_attack", testOrphanSecondaryAttack},
      {"duplicate_primary", testDuplicatePrimaryBeforePairCompletion},
      {"sct_expiry_and_timestamp_guard", testSctExpiryAndTimestampGuard},
      {"configuration_crc_mismatch_blocks_activation",
       testConfigurationCrcMismatchBlocksActivation},
      {"invalid_configuration_table", testInvalidConfigurationTable},
      {"multi_channel_boundary_routing", testMultiChannelBoundaryRouting},
  };

  for (const TestCase& test_case : test_cases) {
    std::cout << "[ RUN      ] " << test_case.name << '\n';
    try {
      test_case.function();
    } catch (const std::exception& exception) {
      ++g_failure_count;
      std::cerr << "EXCEPTION in " << test_case.name << ": "
                << exception.what() << '\n';
    }
    std::cout << "[ DONE     ] " << test_case.name << '\n';
  }

  std::cout << "Checks: " << g_check_count << ", failures: " << g_failure_count
            << '\n';
  return g_failure_count == 0 ? 0 : 1;
}
