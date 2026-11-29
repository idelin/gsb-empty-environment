#include "tls13/tls13.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>

namespace {

int g_failures = 0;

void check_impl(bool condition, const char* expression, const char* file,
                int line) {
  if (!condition) {
    std::cerr << file << ':' << line << ": CHECK failed: " << expression
              << '\n';
    ++g_failures;
  }
}

#define CHECK(expression) \
  check_impl(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

using tls13::Alert;
using tls13::ByteView;
using tls13::Bytes;
using tls13::ContentType;
using tls13::EarlyDataGate;
using tls13::EarlyDataRejection;
using tls13::EarlyDataStrikeRegister;
using tls13::KeyUpdateConfig;
using tls13::KeyUpdateRequest;
using tls13::KeyUpdateState;
using tls13::RecordNonce;
using tls13::ReplayId;
using tls13::Result;
using tls13::TicketAgeStatus;
using tls13::TicketIdentity;
using tls13::TicketInfo;

ReplayId make_replay_id(std::uint8_t seed) {
  ReplayId id{};
  for (std::size_t index = 0; index < id.size(); ++index) {
    id[index] = static_cast<std::uint8_t>(seed + index);
  }
  return id;
}

TicketIdentity make_ticket_identity(std::uint8_t seed) {
  TicketIdentity id{};
  for (std::size_t index = 0; index < id.size(); ++index) {
    id[index] = static_cast<std::uint8_t>(seed + (index * 3U));
  }
  return id;
}

std::uint32_t obfuscate_age(std::uint32_t ticket_age,
                            std::uint32_t ticket_age_add) {
  return static_cast<std::uint32_t>(
      (static_cast<std::uint64_t>(ticket_age) +
       static_cast<std::uint64_t>(ticket_age_add)) &
      0xFFFFFFFFULL);
}

void test_ticket_age_modular_restoration() {
  // 0x00000080 - 0xFFFFFF00 wraps to 0x00000180 (384 ms).
  CHECK(tls13::restore_ticket_age(0x00000080U, 0xFFFFFF00U) == 0x00000180U);
  CHECK(tls13::restore_ticket_age(0x00000000U, 0xFFFFFFFFU) == 0x00000001U);
  CHECK(tls13::restore_ticket_age(0x12345678U, 0x12345678U) == 0U);

  const std::uint64_t now_ms = 1'000'000U;
  TicketInfo ticket;
  ticket.ticket_age_add = 0xFFFFFF00U;
  ticket.issued_at_ms = now_ms - 384U;
  ticket.lifetime_ms = 60'000U;

  const auto valid =
      tls13::verify_ticket_age(ticket, 0x00000080U, now_ms, 10U);
  CHECK(valid.ok());
  CHECK(valid.status == TicketAgeStatus::Valid);
  CHECK(valid.ticket_age_ms == 384U);
  CHECK(valid.expected_age_ms == 384);
  CHECK(valid.deviation_ms == 0);

  // The same reconstructed age is outside a 10 ms clock-skew allowance when
  // local time says the ticket is 1000 ms old.
  TicketInfo older_ticket = ticket;
  older_ticket.issued_at_ms = now_ms - 1000U;
  const auto skew =
      tls13::verify_ticket_age(older_ticket, 0x00000080U, now_ms, 10U);
  CHECK(!skew.ok());
  CHECK(skew.status == TicketAgeStatus::ClockSkew);
  CHECK(skew.deviation_ms == -616);

  // Exactly on the inclusive clock-skew boundary is accepted.
  const auto boundary =
      tls13::verify_ticket_age(older_ticket, 0xFFFFFF00U, now_ms, 1000U);
  CHECK(boundary.ok());
  CHECK(boundary.ticket_age_ms == 0U);

  // One millisecond beyond the boundary is rejected.
  const auto beyond =
      tls13::verify_ticket_age(older_ticket, 0xFFFFFF00U, now_ms, 999U);
  CHECK(!beyond.ok());
  CHECK(beyond.status == TicketAgeStatus::ClockSkew);

  // Server clock slightly behind ticket issuance is handled as signed skew.
  TicketInfo future_ticket = ticket;
  future_ticket.issued_at_ms = now_ms + 50U;
  const auto server_behind =
      tls13::verify_ticket_age(future_ticket, 0xFFFFFF00U, now_ms, 100U);
  CHECK(server_behind.ok());
  CHECK(server_behind.expected_age_ms == -50);
  CHECK(server_behind.deviation_ms == 50);
  const auto server_too_far_behind =
      tls13::verify_ticket_age(future_ticket, 0xFFFFFF00U, now_ms, 49U);
  CHECK(!server_too_far_behind.ok());
  CHECK(server_too_far_behind.status == TicketAgeStatus::ClockSkew);

  // Lifetime is enforced independently of clock skew.
  TicketInfo expired_ticket = ticket;
  expired_ticket.lifetime_ms = 100U;
  const auto expired =
      tls13::verify_ticket_age(expired_ticket, 0x00000080U, now_ms, 10'000U);
  CHECK(!expired.ok());
  CHECK(expired.status == TicketAgeStatus::Expired);
}

void test_double_buffer_replay_window() {
  EarlyDataStrikeRegister::Config config;
  config.slice_ms = 1000U;
  config.max_clock_skew_ms = 1000U;
  EarlyDataStrikeRegister register_cache(config);

  TicketInfo ticket;
  ticket.ticket_age_add = 0U;
  ticket.issued_at_ms = 0U;
  ticket.lifetime_ms = 1'000'000U;

  const auto evaluate = [&](std::uint8_t seed, std::uint64_t now_ms) {
    const std::uint32_t age =
        static_cast<std::uint32_t>(now_ms & 0xFFFFFFFFULL);
    return register_cache.evaluate(ticket, age, make_replay_id(seed), now_ms);
  };

  // Slice 0.
  CHECK(evaluate(1U, 900U).allow_early_data);

  // Flip to slice 1: the old current buffer becomes the previous buffer, so
  // an identifier accepted just before the boundary is still a replay.
  const auto boundary_replay = evaluate(1U, 1000U);
  CHECK(!boundary_replay.allow_early_data);
  CHECK(boundary_replay.rejection == EarlyDataRejection::Replay);

  CHECK(evaluate(2U, 1000U).allow_early_data);
  CHECK(evaluate(2U, 1999U).rejection == EarlyDataRejection::Replay);
  CHECK(evaluate(3U, 1999U).allow_early_data);

  // Flip to slice 2: slice 1 identifiers live in the previous buffer.
  CHECK(evaluate(2U, 2000U).rejection == EarlyDataRejection::Replay);
  CHECK(evaluate(3U, 2000U).rejection == EarlyDataRejection::Replay);

  // The slice-0 identifier has aged out of the two-slice window.
  CHECK(evaluate(1U, 2000U).allow_early_data);
  CHECK(evaluate(4U, 2000U).allow_early_data);

  // Flip to slice 3: slice 2 identifiers are still replay-protected.
  CHECK(evaluate(1U, 3000U).rejection == EarlyDataRejection::Replay);
  CHECK(evaluate(4U, 3000U).rejection == EarlyDataRejection::Replay);

  // A slice-1 identifier is now outside the window again.
  CHECK(evaluate(2U, 3000U).allow_early_data);

  CHECK(register_cache.current_slice() == 3U);
}

void test_non_monotonic_time_does_not_rewind_window() {
  EarlyDataStrikeRegister::Config config;
  config.slice_ms = 1000U;
  config.max_clock_skew_ms = 1000U;
  EarlyDataStrikeRegister register_cache(config);

  TicketInfo ticket;
  ticket.ticket_age_add = 0U;
  ticket.issued_at_ms = 0U;
  ticket.lifetime_ms = 1'000'000U;

  CHECK(register_cache.evaluate(ticket, 1500U, make_replay_id(9U), 1500U)
            .allow_early_data);
  CHECK(register_cache.current_slice() == 1U);

  // A stale timestamp sample must not clear the replay cache.
  const auto stale =
      register_cache.evaluate(ticket, 500U, make_replay_id(9U), 500U);
  CHECK(stale.rejection == EarlyDataRejection::Replay);
  CHECK(register_cache.current_slice() == 1U);
}

void test_multi_slice_gap_expires_both_windows() {
  EarlyDataStrikeRegister::Config config;
  config.slice_ms = 1000U;
  config.max_clock_skew_ms = 1000U;
  EarlyDataStrikeRegister register_cache(config);

  TicketInfo ticket;
  ticket.ticket_age_add = 0U;
  ticket.issued_at_ms = 0U;
  ticket.lifetime_ms = 1'000'000U;

  CHECK(register_cache.evaluate(ticket, 100U, make_replay_id(5U), 100U)
            .allow_early_data);
  CHECK(register_cache.current_slice() == 0U);

  // Jumping over multiple slices discards both buffers: the old identifier is
  // outside the defined current/previous two-slice replay window.
  CHECK(register_cache.evaluate(ticket, 5000U, make_replay_id(5U), 5000U)
            .allow_early_data);
  CHECK(register_cache.current_slice() == 5U);
  CHECK(register_cache.current_entries() == 1U);
  CHECK(register_cache.previous_entries() == 0U);
}

void test_strike_register_config_validation() {
  bool zero_slice_rejected = false;
  try {
    EarlyDataStrikeRegister bad({0U, 0U});
    (void)bad;
  } catch (const std::invalid_argument&) {
    zero_slice_rejected = true;
  }
  CHECK(zero_slice_rejected);

  bool short_slice_rejected = false;
  try {
    EarlyDataStrikeRegister bad({1000U, 5000U});
    (void)bad;
  } catch (const std::invalid_argument&) {
    short_slice_rejected = true;
  }
  CHECK(short_slice_rejected);
}

void test_early_data_gate_ticket_lookup() {
  EarlyDataGate gate;
  const TicketIdentity identity = make_ticket_identity(7U);
  const ReplayId replay = make_replay_id(11U);

  TicketInfo ticket;
  ticket.ticket_age_add = 0xFFFF0000U;
  ticket.issued_at_ms = 5000U;
  ticket.lifetime_ms = 30'000U;

  const auto unknown =
      gate.evaluate(identity, obfuscate_age(1000U, ticket.ticket_age_add),
                    replay, 6000U);
  CHECK(unknown.rejection == EarlyDataRejection::UnknownTicket);

  gate.add_ticket(identity, ticket);

  // Rejected age checks must not poison the replay cache.
  const auto skewed =
      gate.evaluate(identity, obfuscate_age(7000U, ticket.ticket_age_add),
                    replay, 6000U);
  CHECK(skewed.rejection == EarlyDataRejection::ClockSkew);

  const auto accepted =
      gate.evaluate(identity, obfuscate_age(1000U, ticket.ticket_age_add),
                    replay, 6000U);
  CHECK(accepted.allow_early_data);

  const auto replayed =
      gate.evaluate(identity, obfuscate_age(1000U, ticket.ticket_age_add),
                    replay, 6100U);
  CHECK(replayed.rejection == EarlyDataRejection::Replay);

  CHECK(gate.remove_ticket(identity));
  CHECK(!gate.has_ticket(identity));
}

void test_key_update_independent_generations() {
  KeyUpdateConfig config;
  config.soft_limit = 100U;
  config.hard_limit = 200U;
  config.update_rate_window_ms = 10'000U;
  config.max_updates_per_window = 100U;

  KeyUpdateState server(config);
  KeyUpdateState client(config);

  const auto s0 = server.acquire_write();
  const auto s1 = server.acquire_write();
  const auto s2 = server.acquire_write();
  CHECK(s0.ok && s0.generation == 0U && s0.sequence == 0U);
  CHECK(s1.ok && s1.generation == 0U && s1.sequence == 1U);
  CHECK(s2.ok && s2.generation == 0U && s2.sequence == 2U);
  CHECK(server.write_sequence() == 3U);

  const auto read_client_0 = client.acquire_read();
  const auto read_client_1 = client.acquire_read();
  const auto read_client_2 = client.acquire_read();
  CHECK(read_client_0.nonce() == (RecordNonce{0U, 0U}));
  CHECK(read_client_1.nonce() == (RecordNonce{0U, 1U}));
  CHECK(read_client_2.nonce() == (RecordNonce{0U, 2U}));

  // Client rotates only its write generation.
  const auto client_update =
      client.initiate_key_update(KeyUpdateRequest::UpdateRequested);
  CHECK(client_update.ok);
  CHECK(client_update.key_update_nonce == (RecordNonce{0U, 0U}));
  CHECK(client_update.new_write_generation == 1U);
  CHECK(client.write_generation() == 1U);
  CHECK(client.write_sequence() == 0U);
  CHECK(client.read_generation() == 0U);

  const auto read_server_update = server.acquire_read();
  CHECK(read_server_update.nonce() == client_update.key_update_nonce);

  // Server rotates only its read generation.  Its write side remains on the
  // old key and may drain queued plaintext before replying.
  const auto server_receive = server.receive_key_update(
      KeyUpdateRequest::UpdateRequested, 1000U);
  CHECK(server_receive.ok);
  CHECK(server_receive.reply_required);
  CHECK(server_receive.write_generation_for_reply == 0U);
  CHECK(server.read_generation() == 1U);
  CHECK(server.read_sequence() == 0U);
  CHECK(server.write_generation() == 0U);
  CHECK(server.write_sequence() == 3U);

  const auto server_old_key_record = server.acquire_write();
  CHECK(server_old_key_record.ok);
  CHECK(server_old_key_record.generation == 0U);
  CHECK(server_old_key_record.sequence == 3U);
  CHECK(server.reply_pending());

  const auto read_client_old = client.acquire_read();
  CHECK(read_client_old.nonce() == server_old_key_record.nonce());

  // The reply KeyUpdate itself uses old generation sequence 4, then the write
  // key rotates and the next application record starts at sequence 0.
  const auto server_reply = server.send_key_update_reply();
  CHECK(server_reply.ok);
  CHECK(server_reply.key_update_nonce == (RecordNonce{0U, 4U}));
  CHECK(server_reply.new_write_generation == 1U);
  CHECK(server.write_generation() == 1U);
  CHECK(server.write_sequence() == 0U);
  CHECK(!server.reply_pending());

  const auto read_client_reply = client.acquire_read();
  CHECK(read_client_reply.nonce() == server_reply.key_update_nonce);

  const auto client_receive =
      client.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 1100U);
  CHECK(client_receive.ok);
  CHECK(!client_receive.reply_required);
  CHECK(client.read_generation() == 1U);
  CHECK(client.read_sequence() == 0U);

  const auto server_new = server.acquire_write();
  const auto client_new = client.acquire_write();
  CHECK(server_new.generation == 1U && server_new.sequence == 0U);
  CHECK(client_new.generation == 1U && client_new.sequence == 0U);

  const auto read_client_new = client.acquire_read();
  CHECK(read_client_new.nonce() == server_new.nonce());
  const auto read_server_new = server.acquire_read();
  CHECK(read_server_new.nonce() == client_new.nonce());

  // Client performs a second update.  Now the two directions are on different
  // generations at both endpoints while still interoperating correctly.
  const auto client_update2 =
      client.initiate_key_update(KeyUpdateRequest::UpdateNotRequested);
  CHECK(client_update2.ok);
  CHECK(client_update2.key_update_nonce == (RecordNonce{1U, 1U}));
  CHECK(client.write_generation() == 2U);

  const auto read_server_update2 = server.acquire_read();
  CHECK(read_server_update2.nonce() == client_update2.key_update_nonce);

  const auto server_receive2 =
      server.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 1200U);
  CHECK(server_receive2.ok);
  CHECK(!server_receive2.reply_required);
  CHECK(server.read_generation() == 2U);
  CHECK(server.write_generation() == 1U);

  const auto server_different_epoch = server.acquire_write();
  CHECK(server_different_epoch.generation == 1U);
  CHECK(server_different_epoch.sequence == 1U);
  const auto read_client_different_epoch = client.acquire_read();
  CHECK(read_client_different_epoch.nonce() ==
        server_different_epoch.nonce());
  CHECK(server.write_generation() == 1U);
  CHECK(server.read_generation() == 2U);
  CHECK(client.write_generation() == 2U);
  CHECK(client.read_generation() == 1U);
}

void test_soft_limit_auto_rotation() {
  KeyUpdateConfig config;
  config.soft_limit = 2U;
  config.hard_limit = 5U;
  config.update_rate_window_ms = 0U;

  KeyUpdateState state(config);
  std::set<RecordNonce> used_nonces;

  const auto record = [&](const tls13::WritePermit& permit) {
    CHECK(permit.ok);
    CHECK(used_nonces.insert(permit.nonce()).second);
    if (permit.key_update_emitted) {
      CHECK(used_nonces.insert(permit.key_update_nonce).second);
    }
  };

  const auto first = state.acquire_write();
  CHECK(!first.key_update_emitted);
  CHECK(first.generation == 0U && first.sequence == 0U);
  record(first);

  const auto second = state.acquire_write();
  CHECK(!second.key_update_emitted);
  CHECK(second.generation == 0U && second.sequence == 1U);
  record(second);

  // Sequence 2 reaches the soft limit.  A KeyUpdate record consumes old
  // generation sequence 2 and the application record uses generation 1 / 0.
  const auto third = state.acquire_write();
  CHECK(third.key_update_emitted);
  CHECK(third.key_update_nonce == (RecordNonce{0U, 2U}));
  CHECK(third.generation == 1U && third.sequence == 0U);
  record(third);

  const auto fourth = state.acquire_write();
  CHECK(!fourth.key_update_emitted);
  CHECK(fourth.generation == 1U && fourth.sequence == 1U);
  record(fourth);

  const auto fifth = state.acquire_write();
  CHECK(fifth.key_update_emitted);
  CHECK(fifth.key_update_nonce == (RecordNonce{1U, 2U}));
  CHECK(fifth.generation == 2U && fifth.sequence == 0U);
  record(fifth);

  CHECK(state.write_generation() == 2U);
  CHECK(state.write_sequence() == 1U);
  CHECK(used_nonces.size() == 7U);
}

void test_hard_limit_fuses_without_nonce_reuse() {
  KeyUpdateConfig config;
  config.soft_limit = 3U;
  config.hard_limit = 3U;
  config.update_rate_window_ms = 0U;

  KeyUpdateState state(config);
  std::set<RecordNonce> used_nonces;

  const auto first = state.acquire_write();
  const auto second = state.acquire_write();
  const auto third = state.acquire_write();
  CHECK(first.ok && first.sequence == 0U);
  CHECK(second.ok && second.sequence == 1U);
  CHECK(third.ok && third.sequence == 2U);
  used_nonces.insert(first.nonce());
  used_nonces.insert(second.nonce());
  used_nonces.insert(third.nonce());
  CHECK(used_nonces.size() == 3U);

  const auto denied = state.acquire_write();
  CHECK(!denied.ok);
  CHECK(denied.fatal);
  CHECK(denied.alert == Alert::InternalError);
  CHECK(state.fatal());
  CHECK(state.write_generation() == 0U);
  CHECK(state.write_sequence() == 3U);

  // The fused state cannot issue any further nonce, including via an explicit
  // KeyUpdate.
  const auto denied_again = state.acquire_write();
  CHECK(!denied_again.ok);
  CHECK(denied_again.fatal);
  const auto denied_update =
      state.initiate_key_update(KeyUpdateRequest::UpdateNotRequested);
  CHECK(!denied_update.ok);
  CHECK(denied_update.fatal);
  CHECK(used_nonces.size() == 3U);
}

void test_hard_limit_blocks_key_update_record() {
  KeyUpdateConfig config;
  config.soft_limit = 2U;
  config.hard_limit = 2U;

  KeyUpdateState state(config);
  CHECK(state.acquire_write().ok);
  CHECK(state.acquire_write().ok);
  CHECK(state.write_sequence() == 2U);

  const auto update =
      state.initiate_key_update(KeyUpdateRequest::UpdateNotRequested);
  CHECK(!update.ok);
  CHECK(update.fatal);
  CHECK(update.alert == Alert::InternalError);
  CHECK(state.write_generation() == 0U);
  CHECK(state.write_sequence() == 2U);
}

void test_read_side_record_policy_guard() {
  KeyUpdateConfig config;
  config.soft_limit = 2U;
  config.hard_limit = 2U;

  KeyUpdateState state(config);
  const auto first = state.acquire_read();
  const auto second = state.acquire_read();
  CHECK(first.ok && first.sequence == 0U);
  CHECK(second.ok && second.sequence == 1U);
  CHECK(state.read_sequence() == 2U);

  const auto denied = state.acquire_read();
  CHECK(!denied.ok);
  CHECK(denied.fatal);
  CHECK(denied.alert == Alert::UnexpectedMessage);
  CHECK(state.fatal());
}

void test_auto_rotation_satisfies_pending_reply() {
  KeyUpdateConfig config;
  config.soft_limit = 2U;
  config.hard_limit = 5U;
  config.update_rate_window_ms = 0U;

  KeyUpdateState state(config);
  const auto received =
      state.receive_key_update(KeyUpdateRequest::UpdateRequested, 0U);
  CHECK(received.ok);
  CHECK(received.reply_required);
  CHECK(state.reply_pending());
  CHECK(state.read_generation() == 1U);

  CHECK(state.acquire_write().ok);
  CHECK(state.acquire_write().ok);
  CHECK(state.reply_pending());

  // Hitting the soft limit emits KeyUpdate(update_not_requested), which also
  // discharges the outstanding reply obligation.
  const auto automatic = state.acquire_write();
  CHECK(automatic.ok);
  CHECK(automatic.key_update_emitted);
  CHECK(automatic.key_update_request == KeyUpdateRequest::UpdateNotRequested);
  CHECK(automatic.key_update_nonce == (RecordNonce{0U, 2U}));
  CHECK(automatic.generation == 1U && automatic.sequence == 0U);
  CHECK(!state.reply_pending());

  const auto no_longer_pending = state.send_key_update_reply();
  CHECK(!no_longer_pending.ok);
  CHECK(!no_longer_pending.fatal);
}

void test_key_update_rate_limit() {
  KeyUpdateConfig config;
  config.soft_limit = 100U;
  config.hard_limit = 200U;
  config.update_rate_window_ms = 1000U;
  config.max_updates_per_window = 2U;

  KeyUpdateState state(config);
  CHECK(state.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 0U).ok);
  CHECK(state.receive_key_update(KeyUpdateRequest::UpdateRequested, 100U).ok);
  CHECK(state.read_generation() == 2U);

  const auto denied =
      state.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 200U);
  CHECK(!denied.ok);
  CHECK(denied.fatal);
  CHECK(denied.alert == Alert::UnexpectedMessage);
  CHECK(state.fatal());
  CHECK(state.read_generation() == 2U);

  // Sliding-window expiry admits updates again.
  KeyUpdateState refill(config);
  CHECK(refill.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 0U).ok);
  CHECK(refill.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 100U).ok);
  CHECK(refill.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 1100U).ok);
  CHECK(refill.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 1101U).ok);
  const auto refill_denied =
      refill.receive_key_update(KeyUpdateRequest::UpdateNotRequested, 1102U);
  CHECK(!refill_denied.ok);
  CHECK(refill_denied.fatal);
}

void test_key_update_miscellaneous_validation() {
  KeyUpdateConfig disabled_limit;
  disabled_limit.update_rate_window_ms = 0U;
  disabled_limit.max_updates_per_window = 0U;
  KeyUpdateState state(disabled_limit);
  for (std::uint64_t index = 0; index < 32U; ++index) {
    CHECK(state.receive_key_update(KeyUpdateRequest::UpdateNotRequested, index)
              .ok);
  }
  CHECK(state.read_generation() == 32U);

  const auto no_pending_reply = state.send_key_update_reply();
  CHECK(!no_pending_reply.ok);
  CHECK(!no_pending_reply.fatal);
  CHECK(no_pending_reply.alert == Alert::UnexpectedMessage);

  KeyUpdateState invalid(disabled_limit);
  const auto invalid_byte = invalid.receive_key_update_byte(2U, 0U);
  CHECK(!invalid_byte.ok);
  CHECK(invalid_byte.fatal);
  CHECK(invalid_byte.alert == Alert::UnexpectedMessage);
  CHECK(invalid.fatal());

  KeyUpdateState invalid_local(disabled_limit);
  const auto invalid_update = invalid_local.initiate_key_update(
      static_cast<KeyUpdateRequest>(7U));
  CHECK(!invalid_update.ok);
  CHECK(invalid_update.fatal);
  CHECK(invalid_update.alert == Alert::UnexpectedMessage);
  CHECK(invalid_local.fatal());
}

void test_record_limit_defaults() {
  CHECK(tls13::kAeadSoftLimitDefault == 16'777'216ULL);
  CHECK(tls13::kAeadHardLimitDefault == 23'726'566ULL);
  CHECK(tls13::kAeadHardLimitDefault > tls13::kAeadSoftLimitDefault);
}

void test_inner_plaintext_padding() {
  const Bytes content = {std::uint8_t{0x68}, std::uint8_t{0x69}};
  const auto encoded =
      tls13::encode_inner_plaintext(ByteView(content),
                                    ContentType::ApplicationData, 4U);
  CHECK(encoded.ok);
  const Bytes expected = {std::uint8_t{0x68}, std::uint8_t{0x69},
                          std::uint8_t{23}, std::uint8_t{0}, std::uint8_t{0},
                          std::uint8_t{0}, std::uint8_t{0}};
  CHECK(encoded.value == expected);

  const auto decoded = tls13::decode_inner_plaintext(ByteView(encoded.value));
  CHECK(decoded.ok);
  CHECK(decoded.value.content_type == ContentType::ApplicationData);
  CHECK(decoded.value.content.size == 2U);
  CHECK(decoded.value.padding_length == 4U);
  CHECK(decoded.value.copy_content() == content);

  const Bytes trailing_zeros = {std::uint8_t{0x11}, std::uint8_t{0x00},
                                std::uint8_t{0x00}};
  const auto with_zeros = tls13::encode_inner_plaintext(
      ByteView(trailing_zeros), ContentType::Alert, 0U);
  CHECK(with_zeros.ok);
  CHECK(with_zeros.value.size() == 4U);
  const auto zeros_decoded =
      tls13::decode_inner_plaintext(ByteView(with_zeros.value));
  CHECK(zeros_decoded.ok);
  CHECK(zeros_decoded.value.content_type == ContentType::Alert);
  CHECK(zeros_decoded.value.content.size == 3U);
  CHECK(zeros_decoded.value.copy_content() == trailing_zeros);

  const Bytes empty;
  const auto empty_encoded = tls13::encode_inner_plaintext(
      ByteView(empty), ContentType::Handshake, 16383U);
  CHECK(empty_encoded.ok);
  CHECK(empty_encoded.value.size() == 16384U);
  const auto empty_decoded =
      tls13::decode_inner_plaintext(ByteView(empty_encoded.value));
  CHECK(empty_decoded.ok);
  CHECK(empty_decoded.value.content_type == ContentType::Handshake);
  CHECK(empty_decoded.value.content.size == 0U);
  CHECK(empty_decoded.value.padding_length == 16383U);

  const Bytes type_only = {std::uint8_t{22}};
  const auto type_only_decoded =
      tls13::decode_inner_plaintext(ByteView(type_only));
  CHECK(type_only_decoded.ok);
  CHECK(type_only_decoded.value.content_type == ContentType::Handshake);
  CHECK(type_only_decoded.value.content.size == 0U);
  CHECK(type_only_decoded.value.padding_length == 0U);
}

void test_inner_plaintext_malformed() {
  const Bytes all_zero(5U, std::uint8_t{0});
  const auto decoded_zero = tls13::decode_inner_plaintext(ByteView(all_zero));
  CHECK(!decoded_zero.ok);
  CHECK(decoded_zero.alert == Alert::UnexpectedMessage);

  const auto decoded_empty = tls13::decode_inner_plaintext(ByteView());
  CHECK(!decoded_empty.ok);
  CHECK(decoded_empty.alert == Alert::UnexpectedMessage);

  const Bytes invalid_type = {std::uint8_t{0x01}, std::uint8_t{0x00},
                              std::uint8_t{42}};
  const auto decoded_type =
      tls13::decode_inner_plaintext(ByteView(invalid_type));
  CHECK(!decoded_type.ok);
  CHECK(decoded_type.alert == Alert::UnexpectedMessage);

  const auto invalid_encode = tls13::encode_inner_plaintext(
      ByteView(), static_cast<ContentType>(42), 0U);
  CHECK(!invalid_encode.ok);
  CHECK(invalid_encode.alert == Alert::UnexpectedMessage);
}

void test_record_overflow_limits() {
  const Bytes too_much_content(16384U, std::uint8_t{0x41});
  const auto oversized =
      tls13::encode_inner_plaintext(ByteView(too_much_content),
                                    ContentType::ApplicationData, 0U);
  CHECK(!oversized.ok);
  CHECK(oversized.alert == Alert::RecordOverflow);

  const Bytes max_content(16383U, std::uint8_t{0x42});
  const auto max_encoded = tls13::encode_inner_plaintext(
      ByteView(max_content), ContentType::ApplicationData, 0U);
  CHECK(max_encoded.ok);
  CHECK(max_encoded.value.size() == 16384U);

  const auto padding_overflow = tls13::encode_inner_plaintext(
      ByteView(max_content), ContentType::ApplicationData, 1U);
  CHECK(!padding_overflow.ok);
  CHECK(padding_overflow.alert == Alert::RecordOverflow);

  const Bytes oversized_plaintext(16385U, std::uint8_t{0});
  const auto decoded_oversized =
      tls13::decode_inner_plaintext(ByteView(oversized_plaintext));
  CHECK(!decoded_oversized.ok);
  CHECK(decoded_oversized.alert == Alert::RecordOverflow);

  CHECK(tls13::validate_plaintext_length(16384U).ok);
  CHECK(!tls13::validate_plaintext_length(16385U).ok);
  CHECK(tls13::validate_plaintext_length(16385U).alert ==
        Alert::RecordOverflow);

  CHECK(tls13::validate_ciphertext_length(16640U).ok);
  CHECK(!tls13::validate_ciphertext_length(16641U).ok);
  CHECK(tls13::validate_ciphertext_length(16641U).alert ==
        Alert::RecordOverflow);

  CHECK(tls13::validate_record_lengths(16384U, 16640U).ok);
  CHECK(!tls13::validate_record_lengths(16385U, 16640U).ok);
  CHECK(!tls13::validate_record_lengths(1U, 16641U).ok);
}

}  // namespace

int main() {
  test_ticket_age_modular_restoration();
  test_double_buffer_replay_window();
  test_non_monotonic_time_does_not_rewind_window();
  test_multi_slice_gap_expires_both_windows();
  test_strike_register_config_validation();
  test_early_data_gate_ticket_lookup();
  test_key_update_independent_generations();
  test_soft_limit_auto_rotation();
  test_hard_limit_fuses_without_nonce_reuse();
  test_hard_limit_blocks_key_update_record();
  test_read_side_record_policy_guard();
  test_auto_rotation_satisfies_pending_reply();
  test_key_update_rate_limit();
  test_key_update_miscellaneous_validation();
  test_record_limit_defaults();
  test_inner_plaintext_padding();
  test_inner_plaintext_malformed();
  test_record_overflow_limits();

  if (g_failures != 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "all tls13 record-layer tests passed\n";
  return 0;
}
