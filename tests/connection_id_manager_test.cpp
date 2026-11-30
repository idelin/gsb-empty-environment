#include "quic/connection_id_manager.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Check(bool condition, const std::string& message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

std::vector<std::uint8_t> Cid(std::uint8_t seed, std::size_t length = 8) {
  std::vector<std::uint8_t> cid(length);
  for (std::size_t i = 0; i < length; ++i) {
    cid[i] = static_cast<std::uint8_t>(seed + i);
  }
  return cid;
}

quic::NewConnectionIdFrame NewFrame(std::uint64_t sequence,
                                    std::uint64_t retire_prior_to,
                                    std::uint8_t seed,
                                    std::size_t cid_length = 8) {
  quic::NewConnectionIdFrame frame;
  frame.sequence_number = sequence;
  frame.retire_prior_to = retire_prior_to;
  frame.connection_id = Cid(seed, cid_length);
  frame.stateless_reset_token.fill(seed);
  return frame;
}

quic::RetireConnectionIdFrame RetireFrame(std::uint64_t sequence) {
  quic::RetireConnectionIdFrame frame;
  frame.sequence_number = sequence;
  return frame;
}

void TestActiveLimit() {
  quic::ConnectionIdManager manager(2);

  Check(manager.on_new_connection_id(NewFrame(0, 0, 1)).ok(),
        "first NEW_CONNECTION_ID is accepted");
  Check(manager.on_new_connection_id(NewFrame(1, 0, 2)).ok(),
        "second NEW_CONNECTION_ID is accepted");
  Check(manager.active_peer_connection_id_count() == 2,
        "active limit reaches two");

  const auto over_limit = manager.on_new_connection_id(NewFrame(2, 0, 3));
  Check(over_limit.error == quic::ConnectionIdError::kConnectionIdLimitError,
        "third active CID exceeds the configured limit");
  Check(manager.active_peer_connection_id_count() == 2,
        "limit error does not retain the rejected CID");
}

void TestRetirePriorToAllowsReplacementUnderLimit() {
  quic::ConnectionIdManager manager(2);
  Check(manager.on_new_connection_id(NewFrame(0, 0, 10)).ok(),
        "CID zero accepted");
  Check(manager.on_new_connection_id(NewFrame(1, 0, 20)).ok(),
        "CID one accepted");

  const auto result = manager.on_new_connection_id(NewFrame(2, 2, 30));
  Check(result.ok(), "retiring old CIDs makes room for a new CID");
  Check(result.retired_count == 2, "both CIDs below retire_prior_to retired");
  Check(manager.active_peer_connection_id_count() == 1,
        "only the new CID remains active");
  Check(!manager.is_peer_connection_id_active(0) &&
            !manager.is_peer_connection_id_active(1) &&
            manager.is_peer_connection_id_active(2),
        "retirement and insertion state are correct");
}

void TestRetirePriorToCanRemoveInitialPeerCid() {
  quic::ConnectionIdManagerConfig config;
  config.active_connection_id_limit = 1;
  config.initial_peer_connection_id = Cid(70);
  quic::ConnectionIdManager manager(config);

  const auto result = manager.on_new_connection_id(NewFrame(1, 1, 80));
  Check(result.ok(), "retire_prior_to can remove the handshake CID");
  Check(result.retired_count == 1, "handshake CID was retired");
  Check(manager.active_peer_connection_id_count() == 1,
        "new CID replaces the retired handshake CID");
  Check(!manager.is_peer_connection_id_active(0) &&
            manager.is_peer_connection_id_active(1),
        "handshake CID is retired and new CID is active");
}

void TestSameSequenceMustHaveSameContent() {
  quic::ConnectionIdManager manager(4);
  const auto original = NewFrame(7, 0, 40);
  Check(manager.on_new_connection_id(original).ok(), "initial CID accepted");

  const auto duplicate = manager.on_new_connection_id(original);
  Check(duplicate.ok() && duplicate.duplicate,
        "identical duplicate NEW_CONNECTION_ID is a no-op");

  auto different_cid = original;
  different_cid.connection_id[0] ^= 0xff;
  const auto cid_error = manager.on_new_connection_id(different_cid);
  Check(cid_error.error == quic::ConnectionIdError::kProtocolViolation,
        "same sequence with a different CID is a protocol violation");

  auto different_token = original;
  different_token.stateless_reset_token[0] ^= 0xff;
  const auto token_error = manager.on_new_connection_id(different_token);
  Check(token_error.error == quic::ConnectionIdError::kProtocolViolation,
        "same sequence with a different reset token is a protocol violation");
}

void TestFrameEncodingValidation() {
  quic::ConnectionIdManager manager(4);

  const auto zero_length = manager.on_new_connection_id(NewFrame(1, 0, 50, 0));
  Check(zero_length.error == quic::ConnectionIdError::kFrameEncodingError,
        "zero-length CID on a non-zero-length connection is a frame error");

  const auto too_long = manager.on_new_connection_id(NewFrame(1, 0, 50, 21));
  Check(too_long.error == quic::ConnectionIdError::kFrameEncodingError,
        "CID longer than 20 bytes is a frame error");

  const auto bad_retire_prior_to =
      manager.on_new_connection_id(NewFrame(1, 2, 50));
  Check(bad_retire_prior_to.error ==
            quic::ConnectionIdError::kFrameEncodingError,
        "retire_prior_to greater than sequence is a frame error");

  const auto max_length = manager.on_new_connection_id(NewFrame(1, 0, 50, 20));
  Check(max_length.ok(), "20-byte CID is valid");
}

void TestZeroLengthConnectionRejectsNewCid() {
  quic::ConnectionIdManager manager(4, 0);
  const auto result = manager.on_new_connection_id(NewFrame(0, 0, 60));
  Check(result.error == quic::ConnectionIdError::kProtocolViolation,
        "zero-length connection receiving NEW_CONNECTION_ID is a violation");
}

void TestRetireValidationAndDuplicates() {
  quic::ConnectionIdManagerConfig config;
  config.active_connection_id_limit = 2;
  config.initial_local_connection_id_count = 3;
  quic::ConnectionIdManager manager(config);

  manager.begin_packet();
  const auto first = manager.on_retire_connection_id(RetireFrame(1));
  const auto duplicate = manager.on_retire_connection_id(RetireFrame(1));
  manager.end_packet();

  Check(first.ok() && first.replacement_requested(),
        "first retirement requests one replacement");
  Check(duplicate.ok() && duplicate.duplicate &&
            !duplicate.replacement_requested(),
        "duplicate retirement is a no-op");
  Check(manager.retired_local_connection_id_count() == 1,
        "duplicate retirement is not counted twice");

  const auto too_new = manager.on_retire_connection_id(RetireFrame(100));
  Check(too_new.error == quic::ConnectionIdError::kProtocolViolation,
        "RETIRE_CONNECTION_ID at max issued + 1 is a protocol violation");
}

void TestRetirementFloodIsBoundedPerPacket() {
  quic::ConnectionIdManagerConfig config;
  config.active_connection_id_limit = 2;
  config.initial_local_connection_id_count = 1000;
  quic::ConnectionIdManager manager(config);

  manager.begin_packet();
  std::size_t replacements_in_first_packet = 0;
  for (std::uint64_t sequence = 0; sequence < 500; ++sequence) {
    const auto result = manager.on_retire_connection_id(RetireFrame(sequence));
    Check(result.ok(), "flood retire frame remains valid");
    replacements_in_first_packet += result.replacement_requested() ? 1 : 0;
  }
  manager.end_packet();

  Check(replacements_in_first_packet == 1,
        "a packet triggers at most one replacement");
  Check(manager.retired_local_connection_id_count() == 500,
        "all unique retirements are recorded");
  Check(manager.replacement_connection_id_count() <=
            manager.retired_local_connection_id_count(),
        "replacement count never exceeds retired count");

  std::size_t replacements_in_duplicate_packet = 0;
  manager.begin_packet();
  for (std::uint64_t sequence = 0; sequence < 500; ++sequence) {
    const auto result = manager.on_retire_connection_id(RetireFrame(sequence));
    Check(result.ok() && result.duplicate,
          "flooded duplicate retire frames are no-ops");
    replacements_in_duplicate_packet += result.replacement_requested() ? 1 : 0;
  }
  manager.end_packet();

  Check(replacements_in_duplicate_packet == 0,
        "duplicate retirement does not amplify replacements");

  for (std::uint64_t sequence = 500; sequence < 600; ++sequence) {
    manager.begin_packet();
    const auto result = manager.on_retire_connection_id(RetireFrame(sequence));
    manager.end_packet();
    Check(result.ok() && result.replacement_requested(),
          "each new retirement in a new packet gets one replacement");
    Check(manager.replacement_connection_id_count() <=
              manager.retired_local_connection_id_count(),
          "replacement budget remains bounded");
  }
}

}  // namespace

int main() {
  TestActiveLimit();
  TestRetirePriorToAllowsReplacementUnderLimit();
  TestRetirePriorToCanRemoveInitialPeerCid();
  TestSameSequenceMustHaveSameContent();
  TestFrameEncodingValidation();
  TestZeroLengthConnectionRejectsNewCid();
  TestRetireValidationAndDuplicates();
  TestRetirementFloodIsBoundedPerPacket();

  if (failures != 0) {
    std::cerr << failures << " test(s) failed\n";
    return 1;
  }
  std::cout << "all connection ID manager tests passed\n";
  return 0;
}
