#include "nvme_ana.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(condition)                                                           \
  do {                                                                             \
    if (!(condition)) {                                                            \
      std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #condition    \
                << '\n';                                                           \
      ++g_failures;                                                                \
    }                                                                              \
  } while (false)

#define CHECK_EQ(actual, expected)                                                 \
  do {                                                                             \
    const auto check_actual = (actual);                                            \
    const auto check_expected = (expected);                                        \
    if (!(check_actual == check_expected)) {                                       \
      std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK_EQ failed: " #actual    \
                << " != " #expected << '\n';                                       \
      ++g_failures;                                                                \
    }                                                                              \
  } while (false)

using nvme_ana::AnaGroupDescriptor;
using nvme_ana::AnaLogPage;
using nvme_ana::AnaLogParseError;
using nvme_ana::AnaMultipath;
using nvme_ana::AnaState;
using nvme_ana::ApplyStatus;
using nvme_ana::IoAction;
using nvme_ana::IoError;
using nvme_ana::NamespaceId;
using nvme_ana::PathConfig;
using nvme_ana::PathId;
using nvme_ana::TimeMs;

struct GroupSpec {
  std::uint32_t id;
  AnaState state;
  std::vector<NamespaceId> namespaces;
  std::uint64_t change_count{1};
};

void put_le32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
  bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  bytes[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
  bytes[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void put_le64(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint64_t value) {
  for (std::uint32_t index = 0; index < 8U; ++index) {
    bytes[offset + index] =
        static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFU);
  }
}

std::vector<std::uint8_t> encode_log_page(std::uint64_t rgc,
                                          const std::vector<GroupSpec>& groups,
                                          std::size_t page_size = 0) {
  std::vector<std::uint8_t> bytes(16U, 0U);
  put_le64(bytes, 0U, rgc);

  for (const GroupSpec& group : groups) {
    const std::size_t offset = bytes.size();
    const std::size_t descriptor_size =
        24U + group.namespaces.size() * sizeof(std::uint32_t);
    bytes.resize(offset + descriptor_size, 0U);
    put_le32(bytes, offset, group.id);
    put_le32(bytes, offset + 4U,
             static_cast<std::uint32_t>(group.namespaces.size()));
    put_le64(bytes, offset + 8U, group.change_count);
    bytes[offset + 16U] = static_cast<std::uint8_t>(group.state);
    for (std::size_t index = 0; index < group.namespaces.size(); ++index) {
      put_le32(bytes, offset + 24U + index * sizeof(std::uint32_t),
               group.namespaces[index]);
    }
  }

  if (page_size > bytes.size()) {
    bytes.resize(page_size, 0U);
  }
  return bytes;
}

AnaLogPage make_page(std::uint64_t rgc, const std::vector<GroupSpec>& groups) {
  AnaLogPage page;
  page.report_generation_counter = rgc;
  for (const GroupSpec& group : groups) {
    AnaGroupDescriptor descriptor;
    descriptor.ana_group_id = group.id;
    descriptor.change_count = group.change_count;
    descriptor.state = group.state;
    descriptor.namespace_ids = group.namespaces;
    page.groups.push_back(std::move(descriptor));
  }
  return page;
}

void register_two_paths(AnaMultipath& manager) {
  CHECK(manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(manager.register_path(PathConfig{2U, 200U, 0}));
}

void test_log_page_parser() {
  const std::vector<GroupSpec> groups{
      {7U, AnaState::Optimized, {1U, 2U}, 41U},
      {9U, AnaState::NonOptimized, {3U}, 42U},
  };
  const std::vector<std::uint8_t> bytes =
      encode_log_page(0x0123456789ABCDEFULL, groups);

  const auto parsed = nvme_ana::parse_ana_log_page(bytes.data(), bytes.size());
  CHECK(parsed.ok());
  CHECK_EQ(parsed.error, AnaLogParseError::None);
  CHECK_EQ(parsed.bytes_consumed, bytes.size());
  CHECK_EQ(parsed.page.report_generation_counter, 0x0123456789ABCDEFULL);
  CHECK_EQ(parsed.page.groups.size(), static_cast<std::size_t>(2U));
  CHECK_EQ(parsed.page.groups[0].ana_group_id, 7U);
  CHECK_EQ(parsed.page.groups[0].state, AnaState::Optimized);
  CHECK_EQ(parsed.page.groups[0].change_count, 41U);
  CHECK_EQ(parsed.page.groups[0].namespace_ids.size(), static_cast<std::size_t>(2U));
  CHECK_EQ(parsed.page.groups[0].namespace_ids[1], 2U);
  CHECK_EQ(parsed.page.groups[1].ana_group_id, 9U);
  CHECK_EQ(parsed.page.groups[1].state, AnaState::NonOptimized);
  CHECK_EQ(parsed.page.groups[1].namespace_ids[0], 3U);

  const std::vector<std::uint8_t> padded = encode_log_page(5U, groups, 4096U);
  const auto padded_result =
      nvme_ana::parse_ana_log_page(padded.data(), padded.size());
  CHECK(padded_result.ok());
  CHECK_EQ(padded_result.page.groups.size(), static_cast<std::size_t>(2U));
  CHECK_EQ(padded_result.bytes_consumed, bytes.size());

  const auto too_small = nvme_ana::parse_ana_log_page(bytes.data(), 15U);
  CHECK_EQ(too_small.error, AnaLogParseError::BufferTooSmall);

  const auto null_data = nvme_ana::parse_ana_log_page(nullptr, 64U);
  CHECK_EQ(null_data.error, AnaLogParseError::BufferTooSmall);

  std::vector<std::uint8_t> truncated = encode_log_page(1U, groups);
  truncated.resize(16U + 23U, 0U);
  const auto truncated_result =
      nvme_ana::parse_ana_log_page(truncated.data(), truncated.size());
  CHECK_EQ(truncated_result.error, AnaLogParseError::TruncatedDescriptor);

  std::vector<std::uint8_t> bad_state = encode_log_page(1U, groups);
  bad_state[16U + 16U] = 0x7FU;
  const auto bad_state_result =
      nvme_ana::parse_ana_log_page(bad_state.data(), bad_state.size());
  CHECK_EQ(bad_state_result.error, AnaLogParseError::InvalidAnaState);

  const std::vector<GroupSpec> duplicate_group{
      {7U, AnaState::Optimized, {1U}},
      {7U, AnaState::Inaccessible, {2U}},
  };
  const std::vector<std::uint8_t> duplicate_group_bytes =
      encode_log_page(2U, duplicate_group);
  const auto duplicate_group_result = nvme_ana::parse_ana_log_page(
      duplicate_group_bytes.data(), duplicate_group_bytes.size());
  CHECK_EQ(duplicate_group_result.error, AnaLogParseError::DuplicateAnaGroup);

  const std::vector<GroupSpec> duplicate_namespace{
      {7U, AnaState::Optimized, {1U}},
      {8U, AnaState::Optimized, {1U}},
  };
  const std::vector<std::uint8_t> duplicate_namespace_bytes =
      encode_log_page(3U, duplicate_namespace);
  const auto duplicate_namespace_result = nvme_ana::parse_ana_log_page(
      duplicate_namespace_bytes.data(), duplicate_namespace_bytes.size());
  CHECK_EQ(duplicate_namespace_result.error,
           AnaLogParseError::DuplicateNamespace);
}

void test_rgc_monotonicity_and_wrap() {
  CHECK(nvme_ana::rgc_is_newer(101U, 100U));
  CHECK(!nvme_ana::rgc_is_newer(100U, 101U));
  CHECK(!nvme_ana::rgc_is_newer(100U, 100U));
  CHECK(nvme_ana::rgc_is_newer(0U, 0xFFFFFFFFFFFFFFFFULL));
  CHECK(!nvme_ana::rgc_is_newer(0xFFFFFFFFFFFFFFFFULL, 0U));

  nvme_ana::RgcTracker tracker;
  CHECK(tracker.accept(50U));
  CHECK(!tracker.accept(49U));
  CHECK_EQ(tracker.value, 50U);
  CHECK(tracker.accept(51U));
  CHECK_EQ(tracker.value, 51U);
  CHECK(tracker.accept(0U) == false);

  nvme_ana::RgcTracker wrapping_tracker;
  CHECK(wrapping_tracker.accept(0xFFFFFFFFFFFFFFFEULL));
  CHECK(wrapping_tracker.accept(0xFFFFFFFFFFFFFFFFULL));
  CHECK(wrapping_tracker.accept(0U));
  CHECK(!wrapping_tracker.accept(0xFFFFFFFFFFFFFFFEULL));
}

void test_stale_report_is_rejected() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));

  auto result = manager.apply_ana_log(
      1U, make_page(100U, {{10U, AnaState::Optimized, {1U}}}), 1000);
  CHECK_EQ(result.status, ApplyStatus::Applied);
  CHECK_EQ(manager.state(1U, 1U), std::optional<AnaState>(AnaState::Optimized));

  result = manager.apply_ana_log(
      1U, make_page(90U, {{10U, AnaState::Inaccessible, {1U}}}), 1001);
  CHECK_EQ(result.status, ApplyStatus::StaleReport);
  CHECK_EQ(result.accepted_rgc, 100U);
  CHECK_EQ(manager.state(1U, 1U), std::optional<AnaState>(AnaState::Optimized));

  result = manager.apply_ana_log(
      1U, make_page(101U, {{10U, AnaState::Inaccessible, {1U}}}), 1002);
  CHECK_EQ(result.status, ApplyStatus::Applied);
  CHECK_EQ(manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::Inaccessible));

  result = manager.apply_ana_log(
      1U, make_page(100U, {{10U, AnaState::Optimized, {1U}}}), 1003);
  CHECK_EQ(result.status, ApplyStatus::StaleReport);
  CHECK_EQ(manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::Inaccessible));

  AnaMultipath wrapping_manager;
  CHECK(wrapping_manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(wrapping_manager.set_namespace_paths(1U, {1U}));
  CHECK(wrapping_manager
            .apply_ana_log(
                1U, make_page(0xFFFFFFFFFFFFFFFEULL,
                              {{10U, AnaState::Optimized, {1U}}}),
                2000)
            .accepted());
  CHECK(wrapping_manager
            .apply_ana_log(
                1U, make_page(0xFFFFFFFFFFFFFFFFULL,
                              {{10U, AnaState::Inaccessible, {1U}}}),
                2001)
            .accepted());
  CHECK(wrapping_manager
            .apply_ana_log(
                1U, make_page(0U, {{10U, AnaState::Optimized, {1U}}}), 2002)
            .accepted());
  CHECK_EQ(wrapping_manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::Optimized));
  CHECK_EQ(wrapping_manager
               .apply_ana_log(
                   1U, make_page(0xFFFFFFFFFFFFFFFEULL,
                                 {{10U, AnaState::Inaccessible, {1U}}}),
                   2003)
               .status,
           ApplyStatus::StaleReport);
  CHECK_EQ(wrapping_manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::Optimized));
}

void test_transparent_failover_on_data_plane_ana_error() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(10U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(10U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());

  const auto submitted = manager.submit(1U, 0, 0);
  CHECK_EQ(submitted.action, IoAction::Dispatched);
  CHECK_EQ(submitted.path, 1U);
  CHECK_EQ(manager.in_flight_count(), static_cast<std::size_t>(1U));

  const auto rerouted = manager.complete(
      submitted.io_id, nvme_ana::kNvmeScAnaPersistentLoss, 1);
  CHECK_EQ(rerouted.action, IoAction::Dispatched);
  CHECK_EQ(rerouted.io_id, submitted.io_id);
  CHECK_EQ(rerouted.path, 2U);
  CHECK_EQ(rerouted.attempts, 1U);
  CHECK_EQ(manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::PersistentLoss));
  CHECK_EQ(manager.state(2U, 1U), std::optional<AnaState>(AnaState::Optimized));
  CHECK_EQ(manager.in_flight_count(), static_cast<std::size_t>(1U));

  const auto completed = manager.complete(submitted.io_id, 0U, 2);
  CHECK_EQ(completed.action, IoAction::Completed);
  CHECK_EQ(manager.in_flight_count(), static_cast<std::size_t>(0U));
  CHECK_EQ(manager.pending_count(), static_cast<std::size_t>(0U));
}

void test_stale_report_does_not_wake_waiters() {
  nvme_ana::AnaManagerConfig config;
  config.anatt_ms = 1000;
  AnaMultipath manager(config);
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(5U, {{10U, AnaState::Inaccessible, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(5U, {{10U, AnaState::Change, {1U}}}), 0).accepted());

  const auto waiting = manager.submit(1U, 0, 10);
  CHECK_EQ(waiting.action, IoAction::Requeued);

  const auto stale = manager.apply_ana_log(
      1U, make_page(4U, {{10U, AnaState::Optimized, {1U}}}), 20);
  CHECK_EQ(stale.status, ApplyStatus::StaleReport);
  CHECK(stale.ready_ios.empty());
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));
  CHECK_EQ(manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::Inaccessible));

  const auto fresh = manager.apply_ana_log(
      1U, make_page(6U, {{10U, AnaState::Optimized, {1U}}}), 30);
  CHECK_EQ(fresh.ready_ios.size(), static_cast<std::size_t>(1U));
  CHECK_EQ(fresh.ready_ios[0].action, IoAction::Dispatched);
  CHECK_EQ(fresh.ready_ios[0].io_id, waiting.io_id);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(0U));
  CHECK_EQ(manager.complete(waiting.io_id, 0U, 31).action,
           IoAction::Completed);
}

void test_retry_limit() {
  nvme_ana::AnaManagerConfig config;
  config.max_retries = 1U;
  config.anatt_ms = 1000;
  AnaMultipath manager(config);
  CHECK(manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(manager.register_path(PathConfig{2U, 200U, 0}));
  CHECK(manager.register_path(PathConfig{3U, 300U, 0}));
  CHECK(manager.set_namespace_paths(1U, {1U, 2U, 3U}));
  for (const PathId path : {1U, 2U, 3U}) {
    CHECK(manager.apply_ana_log(
        path, make_page(1U, {{1U, AnaState::Optimized, {1U}}}), 0).accepted());
  }

  const auto submitted = manager.submit(1U, 0, 0);
  CHECK_EQ(submitted.action, IoAction::Dispatched);
  const auto first_retry = manager.complete(
      submitted.io_id, nvme_ana::kNvmeScAnaInaccessible, 1);
  CHECK_EQ(first_retry.action, IoAction::Dispatched);
  CHECK_EQ(first_retry.attempts, 1U);

  const auto exhausted = manager.complete(
      submitted.io_id, nvme_ana::kNvmeScAnaTransition, 2);
  CHECK_EQ(exhausted.action, IoAction::Failed);
  CHECK_EQ(exhausted.error, IoError::RetryExhausted);
  CHECK_EQ(exhausted.attempts, 2U);
}

void test_inaccessible_requeue_then_recovery() {
  nvme_ana::AnaManagerConfig config;
  config.anatt_ms = 1000;
  AnaMultipath manager(config);
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Inaccessible, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Change, {1U}}}), 0).accepted());

  const auto waiting = manager.submit(1U, 0, 100);
  CHECK_EQ(waiting.action, IoAction::Requeued);
  CHECK_EQ(waiting.deadline_ms, 1100);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));
  CHECK_EQ(manager.in_flight_count(), static_cast<std::size_t>(0U));

  const auto still_waiting = manager.drain(1099);
  CHECK(still_waiting.empty());
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));

  const auto recovery = manager.apply_ana_log(
      2U, make_page(2U, {{10U, AnaState::Optimized, {1U}}}), 1100);
  CHECK_EQ(recovery.status, ApplyStatus::Applied);
  CHECK_EQ(recovery.ready_ios.size(), static_cast<std::size_t>(1U));
  CHECK_EQ(recovery.ready_ios[0].action, IoAction::Dispatched);
  CHECK_EQ(recovery.ready_ios[0].io_id, waiting.io_id);
  CHECK_EQ(recovery.ready_ios[0].path, 2U);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(0U));
  CHECK_EQ(manager.in_flight_count(), static_cast<std::size_t>(1U));

  CHECK_EQ(manager.complete(waiting.io_id, 0U, 1101).action,
           IoAction::Completed);
}

void test_data_plane_transient_requeues_single_path() {
  nvme_ana::AnaManagerConfig config;
  config.anatt_ms = 1000;
  AnaMultipath manager(config);
  CHECK(manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(manager.set_namespace_paths(1U, {1U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());

  const auto submitted = manager.submit(1U, 0, 0);
  CHECK_EQ(submitted.action, IoAction::Dispatched);
  const auto requeued = manager.complete(
      submitted.io_id, nvme_ana::kNvmeScAnaInaccessible, 1);
  CHECK_EQ(requeued.action, IoAction::Requeued);
  CHECK_EQ(requeued.error, IoError::None);
  CHECK_EQ(requeued.deadline_ms, 1001);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));

  const auto recovered = manager.apply_ana_log(
      1U, make_page(2U, {{10U, AnaState::Optimized, {1U}}}), 2);
  CHECK_EQ(recovered.ready_ios.size(), static_cast<std::size_t>(1U));
  CHECK_EQ(recovered.ready_ios[0].action, IoAction::Dispatched);
  CHECK_EQ(recovered.ready_ios[0].io_id, submitted.io_id);
  CHECK_EQ(manager.complete(submitted.io_id, 0U, 3).action,
           IoAction::Completed);
}

void test_anatt_timeout_releases_waiters() {
  nvme_ana::AnaManagerConfig config;
  config.anatt_ms = 1000;
  AnaMultipath manager(config);
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Inaccessible, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Change, {1U}}}), 0).accepted());

  const auto waiting = manager.submit(1U, 0, 0);
  CHECK_EQ(waiting.action, IoAction::Requeued);
  CHECK_EQ(waiting.deadline_ms, 1000);

  CHECK(manager.drain(999).empty());
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));

  const auto expired = manager.drain(1001);
  CHECK_EQ(expired.size(), static_cast<std::size_t>(1U));
  CHECK_EQ(expired[0].action, IoAction::Failed);
  CHECK_EQ(expired[0].error, IoError::AnattTimeout);
  CHECK_EQ(expired[0].io_id, waiting.io_id);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(0U));
  CHECK_EQ(manager.pending_count(), static_cast<std::size_t>(0U));
}

void test_persistent_loss_fast_fail() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::PersistentLoss, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::PersistentLoss, {1U}}}), 0).accepted());

  const auto direct = manager.submit(1U, 0, 0);
  CHECK_EQ(direct.action, IoAction::Failed);
  CHECK_EQ(direct.error, IoError::AllPathsPersistentLoss);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(0U));

  CHECK(manager.apply_ana_log(
      1U, make_page(2U, {{10U, AnaState::Inaccessible, {1U}}}), 1).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(2U, {{10U, AnaState::Inaccessible, {1U}}}), 1).accepted());

  const auto waiting = manager.submit(1U, 0, 2);
  CHECK_EQ(waiting.action, IoAction::Requeued);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));

  const auto one_lost = manager.apply_ana_log(
      1U, make_page(3U, {{10U, AnaState::PersistentLoss, {1U}}}), 3);
  CHECK(one_lost.ready_ios.empty());
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(1U));

  const auto all_lost = manager.apply_ana_log(
      2U, make_page(3U, {{10U, AnaState::PersistentLoss, {1U}}}), 3);
  CHECK_EQ(all_lost.ready_ios.size(), static_cast<std::size_t>(1U));
  CHECK_EQ(all_lost.ready_ios[0].action, IoAction::Failed);
  CHECK_EQ(all_lost.ready_ios[0].error, IoError::AllPathsPersistentLoss);
  CHECK_EQ(manager.requeue_depth(), static_cast<std::size_t>(0U));

  CHECK(manager.apply_ana_log(
      1U, make_page(4U, {{10U, AnaState::Optimized, {1U}}}), 4).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(4U, {{10U, AnaState::Optimized, {1U}}}), 4).accepted());
  const auto dispatched = manager.submit(1U, 0, 5);
  CHECK_EQ(dispatched.action, IoAction::Dispatched);
  const auto first_path_loss = manager.complete(
      dispatched.io_id, nvme_ana::kNvmeScAnaPersistentLoss, 6);
  CHECK_EQ(first_path_loss.action, IoAction::Dispatched);
  const auto all_paths_loss = manager.complete(
      dispatched.io_id, nvme_ana::kNvmeScAnaPersistentLoss, 7);
  CHECK_EQ(all_paths_loss.action, IoAction::Failed);
  CHECK_EQ(all_paths_loss.error, IoError::AllPathsPersistentLoss);
}

void test_optimized_preference_and_recovery() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::NonOptimized, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());

  auto decision = manager.submit(1U, 0, 0);
  CHECK_EQ(decision.action, IoAction::Dispatched);
  CHECK_EQ(decision.path, 2U);
  CHECK_EQ(decision.state, AnaState::Optimized);
  CHECK_EQ(manager.complete(decision.io_id, 0U, 1).action, IoAction::Completed);

  CHECK(manager.apply_ana_log(
      1U, make_page(2U, {{10U, AnaState::Optimized, {1U}}}), 2).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(2U, {{10U, AnaState::NonOptimized, {1U}}}), 2).accepted());

  decision = manager.submit(1U, 0, 3);
  CHECK_EQ(decision.action, IoAction::Dispatched);
  CHECK_EQ(decision.path, 1U);
  CHECK_EQ(decision.state, AnaState::Optimized);
  CHECK_EQ(manager.complete(decision.io_id, 0U, 4).action, IoAction::Completed);
}

void test_non_optimized_fallback() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::NonOptimized, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Inaccessible, {1U}}}), 0).accepted());

  const auto decision = manager.submit(1U, 0, 0);
  CHECK_EQ(decision.action, IoAction::Dispatched);
  CHECK_EQ(decision.path, 1U);
  CHECK_EQ(decision.state, AnaState::NonOptimized);
  CHECK_EQ(manager.complete(decision.io_id, 0U, 1).action, IoAction::Completed);
}

void test_numa_affinity_then_queue_depth() {
  AnaMultipath manager;
  CHECK(manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(manager.register_path(PathConfig{2U, 200U, 0}));
  CHECK(manager.register_path(PathConfig{3U, 300U, 1}));
  CHECK(manager.set_namespace_paths(1U, {1U, 2U, 3U}));
  for (const PathId path : {1U, 2U, 3U}) {
    CHECK(manager.apply_ana_log(
        path, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());
  }

  const auto same_numa = manager.submit(1U, 1, 0);
  CHECK_EQ(same_numa.path, 3U);
  const auto same_numa_again = manager.submit(1U, 1, 0);
  CHECK_EQ(same_numa_again.path, 3U);

  const auto other_numa = manager.submit(1U, 0, 0);
  CHECK(other_numa.path == 1U || other_numa.path == 2U);
  CHECK_EQ(other_numa.state, AnaState::Optimized);

  CHECK_EQ(manager.path_info(3U)->active_queue_depth, 2U);
  CHECK_EQ(manager.path_info(1U)->active_queue_depth +
               manager.path_info(2U)->active_queue_depth,
           1U);
}

void test_queue_depth_round_robin() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());

  std::uint32_t path1_count = 0;
  std::uint32_t path2_count = 0;
  for (std::uint32_t index = 0; index < 8U; ++index) {
    const auto decision = manager.submit(1U, 0, 0);
    CHECK_EQ(decision.action, IoAction::Dispatched);
    if (decision.path == 1U) {
      ++path1_count;
    } else if (decision.path == 2U) {
      ++path2_count;
    } else {
      CHECK(false);
    }
  }
  CHECK_EQ(path1_count, 4U);
  CHECK_EQ(path2_count, 4U);
  CHECK_EQ(manager.path_info(1U)->active_queue_depth, 4U);
  CHECK_EQ(manager.path_info(2U)->active_queue_depth, 4U);
}

void test_numa_distance_priority_over_queue_depth() {
  AnaMultipath manager;
  CHECK(manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(manager.register_path(PathConfig{2U, 200U, 2}));
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.set_numa_distance(0, 2, 9U));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());

  const auto first = manager.submit(1U, 0, 0);
  CHECK_EQ(first.path, 1U);
  const auto second = manager.submit(1U, 0, 0);
  CHECK_EQ(second.path, 1U);

  const auto local = manager.select_route(1U, 0);
  CHECK_EQ(local.numa_distance, 0U);
  CHECK_EQ(local.queue_depth, 2U);

  const auto remote = manager.select_route(1U, 2);
  CHECK_EQ(remote.path, 2U);
  CHECK_EQ(remote.numa_distance, 0U);
}

void test_ana_group_wide_degradation() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.set_namespace_paths(2U, {1U, 2U}));
  CHECK(manager.set_namespace_paths(3U, {1U, 2U}));

  CHECK(manager.apply_ana_log(
              1U,
              make_page(1U,
                        {{7U, AnaState::Optimized, {1U, 2U}},
                         {8U, AnaState::Optimized, {3U}}}),
              0)
            .accepted());
  CHECK(manager.apply_ana_log(
              2U,
              make_page(1U,
                        {{7U, AnaState::Optimized, {1U, 2U}},
                         {8U, AnaState::Optimized, {3U}}}),
              0)
            .accepted());

  const auto io = manager.submit(1U, 0, 0);
  CHECK_EQ(io.path, 1U);
  const auto rerouted =
      manager.complete(io.io_id, nvme_ana::kNvmeScAnaInaccessible, 1);
  CHECK_EQ(rerouted.action, IoAction::Dispatched);
  CHECK_EQ(rerouted.path, 2U);

  CHECK_EQ(manager.state(1U, 1U),
           std::optional<AnaState>(AnaState::Inaccessible));
  CHECK_EQ(manager.state(1U, 2U),
           std::optional<AnaState>(AnaState::Inaccessible));
  CHECK_EQ(manager.state(1U, 3U), std::optional<AnaState>(AnaState::Optimized));
  CHECK_EQ(manager.state(2U, 2U), std::optional<AnaState>(AnaState::Optimized));

  const auto namespace_two = manager.submit(2U, 0, 2);
  CHECK_EQ(namespace_two.path, 2U);
  CHECK_EQ(manager.complete(namespace_two.io_id, 0U, 3).action,
           IoAction::Completed);
}

void test_non_ana_error_is_not_retried() {
  AnaMultipath manager;
  register_two_paths(manager);
  CHECK(manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());
  CHECK(manager.apply_ana_log(
      2U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());

  const auto io = manager.submit(1U, 0, 0);
  CHECK_EQ(io.action, IoAction::Dispatched);
  const auto failed = manager.complete(io.io_id, 0x0004U, 1);
  CHECK_EQ(failed.action, IoAction::Failed);
  CHECK_EQ(failed.error, IoError::NonAnaPathError);
  CHECK_EQ(failed.nvme_status, 0x0004U);
  CHECK_EQ(manager.in_flight_count(), static_cast<std::size_t>(0U));
  CHECK_EQ(manager.state(1U, 1U), std::optional<AnaState>(AnaState::Optimized));
}

void test_invalid_operations() {
  AnaMultipath manager;
  CHECK(!manager.register_path(PathConfig{nvme_ana::kInvalidPathId, 1U, 0}));
  CHECK(manager.register_path(PathConfig{1U, 100U, 0}));
  CHECK(!manager.register_path(PathConfig{1U, 101U, 0}));
  CHECK(!manager.set_namespace_paths(1U, {1U, 2U}));
  CHECK(!manager.add_namespace_path(1U, 2U));
  CHECK(!manager.set_numa_distance(-1, 0, 1U));
  CHECK_EQ(manager.select_route(1U, 0).found, false);

  const auto missing = manager.complete(999U, 0U, 0);
  CHECK_EQ(missing.error, IoError::InvalidIoId);

  const auto no_paths = manager.submit(42U, 0, 0);
  CHECK_EQ(no_paths.action, IoAction::Failed);
  CHECK_EQ(no_paths.error, IoError::NoPathsConfigured);

  CHECK(manager.set_namespace_paths(1U, {1U}));
  CHECK(manager.apply_ana_log(
      1U, make_page(1U, {{10U, AnaState::Optimized, {1U}}}), 0).accepted());
  const auto io = manager.submit_with_id(7U, 1U, 2, 0);
  CHECK_EQ(io.action, IoAction::Dispatched);
  CHECK_EQ(io.io_id, 7U);
  const auto duplicate = manager.submit_with_id(7U, 1U, 0, 0);
  CHECK_EQ(duplicate.action, IoAction::Failed);
  CHECK_EQ(duplicate.error, IoError::DuplicateIoId);
}

}  // namespace

int main() {
  test_log_page_parser();
  test_rgc_monotonicity_and_wrap();
  test_stale_report_is_rejected();
  test_transparent_failover_on_data_plane_ana_error();
  test_stale_report_does_not_wake_waiters();
  test_retry_limit();
  test_inaccessible_requeue_then_recovery();
  test_data_plane_transient_requeues_single_path();
  test_anatt_timeout_releases_waiters();
  test_persistent_loss_fast_fail();
  test_optimized_preference_and_recovery();
  test_non_optimized_fallback();
  test_numa_affinity_then_queue_depth();
  test_queue_depth_round_robin();
  test_numa_distance_priority_over_queue_depth();
  test_ana_group_wide_degradation();
  test_non_ana_error_is_not_retried();
  test_invalid_operations();

  if (g_failures != 0) {
    std::cerr << g_failures << " test checks failed\n";
    return 1;
  }
  std::cout << "all nvme_ana tests passed\n";
  return 0;
}
