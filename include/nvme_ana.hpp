#ifndef NVME_ANA_HPP
#define NVME_ANA_HPP

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nvme_ana {

using NamespaceId = std::uint32_t;
using PathId = std::uint32_t;
using IoId = std::uint64_t;
using TimeMs = std::int64_t;

inline constexpr PathId kInvalidPathId = std::numeric_limits<PathId>::max();

inline constexpr std::uint16_t kNvmeScAnaPersistentLoss = 0x0301U;
inline constexpr std::uint16_t kNvmeScAnaInaccessible = 0x0302U;
inline constexpr std::uint16_t kNvmeScAnaTransition = 0x0303U;

enum class AnaState : std::uint8_t {
  Unknown = 0x00,
  Optimized = 0x01,
  NonOptimized = 0x02,
  Inaccessible = 0x03,
  PersistentLoss = 0x04,
  Change = 0x05,
};

enum class AnaLogParseError : std::uint8_t {
  None,
  BufferTooSmall,
  TruncatedDescriptor,
  InvalidAnaState,
  DuplicateAnaGroup,
  DuplicateNamespace,
};

enum class ApplyStatus : std::uint8_t {
  Applied,
  StaleReport,
  UnknownPath,
};

enum class IoAction : std::uint8_t {
  Dispatched,
  Requeued,
  Completed,
  Failed,
};

enum class IoError : std::uint8_t {
  None,
  NoPathsConfigured,
  AllPathsPersistentLoss,
  AnattTimeout,
  RetryExhausted,
  InvalidIoId,
  DuplicateIoId,
  InvalidIoState,
  NonAnaPathError,
};

inline const char* to_string(AnaState state) noexcept {
  switch (state) {
    case AnaState::Unknown:
      return "unknown";
    case AnaState::Optimized:
      return "optimized";
    case AnaState::NonOptimized:
      return "non-optimized";
    case AnaState::Inaccessible:
      return "inaccessible";
    case AnaState::PersistentLoss:
      return "persistent-loss";
    case AnaState::Change:
      return "change";
  }
  return "invalid";
}

inline const char* to_string(AnaLogParseError error) noexcept {
  switch (error) {
    case AnaLogParseError::None:
      return "none";
    case AnaLogParseError::BufferTooSmall:
      return "buffer-too-small";
    case AnaLogParseError::TruncatedDescriptor:
      return "truncated-descriptor";
    case AnaLogParseError::InvalidAnaState:
      return "invalid-ana-state";
    case AnaLogParseError::DuplicateAnaGroup:
      return "duplicate-ana-group";
    case AnaLogParseError::DuplicateNamespace:
      return "duplicate-namespace";
  }
  return "invalid";
}

inline const char* to_string(ApplyStatus status) noexcept {
  switch (status) {
    case ApplyStatus::Applied:
      return "applied";
    case ApplyStatus::StaleReport:
      return "stale-report";
    case ApplyStatus::UnknownPath:
      return "unknown-path";
  }
  return "invalid";
}

inline const char* to_string(IoAction action) noexcept {
  switch (action) {
    case IoAction::Dispatched:
      return "dispatched";
    case IoAction::Requeued:
      return "requeued";
    case IoAction::Completed:
      return "completed";
    case IoAction::Failed:
      return "failed";
  }
  return "invalid";
}

inline const char* to_string(IoError error) noexcept {
  switch (error) {
    case IoError::None:
      return "none";
    case IoError::NoPathsConfigured:
      return "no-paths-configured";
    case IoError::AllPathsPersistentLoss:
      return "all-paths-persistent-loss";
    case IoError::AnattTimeout:
      return "anatt-timeout";
    case IoError::RetryExhausted:
      return "retry-exhausted";
    case IoError::InvalidIoId:
      return "invalid-io-id";
    case IoError::DuplicateIoId:
      return "duplicate-io-id";
    case IoError::InvalidIoState:
      return "invalid-io-state";
    case IoError::NonAnaPathError:
      return "non-ana-path-error";
  }
  return "invalid";
}

inline std::optional<AnaState> ana_state_from_value(std::uint8_t value) noexcept {
  switch (value) {
    case 0x01U:
      return AnaState::Optimized;
    case 0x02U:
      return AnaState::NonOptimized;
    case 0x03U:
      return AnaState::Inaccessible;
    case 0x04U:
      return AnaState::PersistentLoss;
    case 0x05U:
      return AnaState::Change;
    default:
      return std::nullopt;
  }
}

inline bool is_healthy(AnaState state) noexcept {
  return state == AnaState::Optimized || state == AnaState::NonOptimized;
}

inline bool is_transient(AnaState state) noexcept {
  return state == AnaState::Inaccessible || state == AnaState::Change;
}

inline bool is_ana_status(std::uint16_t status) noexcept {
  return status == kNvmeScAnaPersistentLoss || status == kNvmeScAnaInaccessible ||
         status == kNvmeScAnaTransition;
}

inline std::optional<AnaState> ana_state_for_status(std::uint16_t status) noexcept {
  switch (status) {
    case kNvmeScAnaPersistentLoss:
      return AnaState::PersistentLoss;
    case kNvmeScAnaInaccessible:
      return AnaState::Inaccessible;
    case kNvmeScAnaTransition:
      return AnaState::Change;
    default:
      return std::nullopt;
  }
}

constexpr bool rgc_is_newer(std::uint64_t candidate, std::uint64_t current) noexcept {
  return candidate != current &&
         static_cast<std::uint64_t>(candidate - current) < (std::uint64_t{1} << 63U);
}

struct RgcTracker {
  std::uint64_t value{0};
  bool valid{false};

  bool accept(std::uint64_t candidate) noexcept {
    if (!valid) {
      value = candidate;
      valid = true;
      return true;
    }
    if (!rgc_is_newer(candidate, value)) {
      return false;
    }
    value = candidate;
    return true;
  }
};

struct AnaGroupDescriptor {
  std::uint32_t ana_group_id{0};
  std::uint64_t change_count{0};
  AnaState state{AnaState::Unknown};
  std::vector<NamespaceId> namespace_ids;
};

struct AnaLogPage {
  std::uint64_t report_generation_counter{0};
  std::vector<AnaGroupDescriptor> groups;
};

struct AnaLogParseResult {
  AnaLogPage page;
  AnaLogParseError error{AnaLogParseError::None};
  std::size_t bytes_consumed{0};

  bool ok() const noexcept {
    return error == AnaLogParseError::None;
  }
};

namespace detail {

inline std::uint32_t read_le32(const std::uint8_t* data) noexcept {
  return static_cast<std::uint32_t>(data[0]) |
         (static_cast<std::uint32_t>(data[1]) << 8U) |
         (static_cast<std::uint32_t>(data[2]) << 16U) |
         (static_cast<std::uint32_t>(data[3]) << 24U);
}

inline std::uint64_t read_le64(const std::uint8_t* data) noexcept {
  std::uint64_t value = 0;
  for (std::uint32_t index = 0; index < 8U; ++index) {
    value |= static_cast<std::uint64_t>(data[index]) << (8U * index);
  }
  return value;
}

inline bool all_zero(const std::uint8_t* data, std::size_t size) noexcept {
  for (std::size_t index = 0; index < size; ++index) {
    if (data[index] != 0U) {
      return false;
    }
  }
  return true;
}

}  // namespace detail

inline AnaLogParseResult parse_ana_log_page(const std::uint8_t* data, std::size_t size) {
  AnaLogParseResult result;
  if (data == nullptr || size < 16U) {
    result.error = AnaLogParseError::BufferTooSmall;
    return result;
  }

  result.page.report_generation_counter = detail::read_le64(data);

  std::size_t offset = 16U;
  std::unordered_set<std::uint32_t> groups_seen;
  std::unordered_set<std::uint32_t> namespaces_seen;

  while (offset < size) {
    const std::size_t remaining = size - offset;
    if (remaining < 24U) {
      if (detail::all_zero(data + offset, remaining)) {
        break;
      }
      result.error = AnaLogParseError::TruncatedDescriptor;
      return result;
    }

    const std::uint32_t group_id = detail::read_le32(data + offset);
    const std::uint32_t namespace_count = detail::read_le32(data + offset + 4U);
    const std::uint64_t change_count = detail::read_le64(data + offset + 8U);
    const std::uint8_t state_value = data[offset + 16U];

    if (group_id == 0U && namespace_count == 0U && change_count == 0U && state_value == 0U &&
        detail::all_zero(data + offset, remaining)) {
      break;
    }

    const std::optional<AnaState> state = ana_state_from_value(state_value);
    if (!state.has_value()) {
      result.error = AnaLogParseError::InvalidAnaState;
      return result;
    }

    const std::size_t namespace_bytes =
        static_cast<std::size_t>(namespace_count) * sizeof(std::uint32_t);
    if (namespace_bytes > remaining - 24U) {
      result.error = AnaLogParseError::TruncatedDescriptor;
      return result;
    }

    if (!groups_seen.insert(group_id).second) {
      result.error = AnaLogParseError::DuplicateAnaGroup;
      return result;
    }

    AnaGroupDescriptor descriptor;
    descriptor.ana_group_id = group_id;
    descriptor.change_count = change_count;
    descriptor.state = *state;
    descriptor.namespace_ids.reserve(static_cast<std::size_t>(namespace_count));

    for (std::uint32_t index = 0; index < namespace_count; ++index) {
      const std::size_t ns_offset =
          offset + 24U + static_cast<std::size_t>(index) * sizeof(std::uint32_t);
      const std::uint32_t namespace_id = detail::read_le32(data + ns_offset);
      if (!namespaces_seen.insert(namespace_id).second) {
        result.error = AnaLogParseError::DuplicateNamespace;
        return result;
      }
      descriptor.namespace_ids.push_back(namespace_id);
    }

    offset += 24U + namespace_bytes;
    result.page.groups.push_back(std::move(descriptor));
  }

  result.bytes_consumed = offset;
  return result;
}

struct AnaManagerConfig {
  std::uint32_t max_retries{3};
  TimeMs anatt_ms{60000};
};

struct PathConfig {
  PathId id{0};
  std::uint32_t controller_id{0};
  int numa_node{-1};
};

struct PathInfo {
  PathId id{0};
  std::uint32_t controller_id{0};
  int numa_node{-1};
  std::uint32_t active_queue_depth{0};
  std::uint64_t report_generation_counter{0};
  bool has_report_generation_counter{false};
};

struct RouteInfo {
  bool found{false};
  PathId path{kInvalidPathId};
  AnaState state{AnaState::Unknown};
  std::uint32_t numa_distance{0};
  std::uint32_t queue_depth{0};
};

struct IoDecision {
  IoAction action{IoAction::Failed};
  IoError error{IoError::None};
  IoId io_id{0};
  NamespaceId nsid{0};
  PathId path{kInvalidPathId};
  AnaState state{AnaState::Unknown};
  std::uint16_t nvme_status{0};
  std::uint32_t attempts{0};
  TimeMs deadline_ms{0};
};

struct ApplyResult {
  ApplyStatus status{ApplyStatus::UnknownPath};
  std::uint64_t accepted_rgc{0};
  std::size_t updated_namespace_count{0};
  std::vector<IoDecision> ready_ios;

  bool accepted() const noexcept {
    return status == ApplyStatus::Applied;
  }
};

class AnaMultipath {
 public:
  explicit AnaMultipath(AnaManagerConfig config = {})
      : max_retries_(config.max_retries),
        anatt_ms_(config.anatt_ms < 0 ? 0 : config.anatt_ms) {}

  AnaMultipath(const AnaMultipath&) = delete;
  AnaMultipath& operator=(const AnaMultipath&) = delete;
  AnaMultipath(AnaMultipath&&) = delete;
  AnaMultipath& operator=(AnaMultipath&&) = delete;

  static TimeMs current_time_ms() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<TimeMs>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
  }

  bool register_path(const PathConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (config.id == kInvalidPathId) {
      return false;
    }
    PathRecord record;
    record.config = config;
    return paths_.emplace(config.id, std::move(record)).second;
  }

  bool set_namespace_paths(NamespaceId namespace_id, const std::vector<PathId>& paths) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PathId> unique_paths;
    unique_paths.reserve(paths.size());
    for (const PathId path : paths) {
      if (paths_.find(path) == paths_.end()) {
        return false;
      }
      if (std::find(unique_paths.begin(), unique_paths.end(), path) == unique_paths.end()) {
        unique_paths.push_back(path);
      }
    }
    if (unique_paths.empty()) {
      namespace_paths_.erase(namespace_id);
    } else {
      namespace_paths_[namespace_id] = std::move(unique_paths);
    }
    return true;
  }

  bool add_namespace_path(NamespaceId namespace_id, PathId path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (paths_.find(path) == paths_.end()) {
      return false;
    }
    std::vector<PathId>& paths = namespace_paths_[namespace_id];
    if (std::find(paths.begin(), paths.end(), path) == paths.end()) {
      paths.push_back(path);
    }
    return true;
  }

  bool set_numa_distance(int from_node, int to_node, std::uint32_t distance) {
    if (from_node < 0 || to_node < 0) {
      return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    numa_distances_[{from_node, to_node}] = distance;
    numa_distances_[{to_node, from_node}] = distance;
    return true;
  }

  void set_max_retries(std::uint32_t max_retries) {
    std::lock_guard<std::mutex> lock(mutex_);
    max_retries_ = max_retries;
  }

  void set_anatt_ms(TimeMs anatt_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    anatt_ms_ = anatt_ms < 0 ? 0 : anatt_ms;
  }

  ApplyResult apply_ana_log(PathId path_id, const AnaLogPage& page,
                            TimeMs now_ms = current_time_ms()) {
    std::lock_guard<std::mutex> lock(mutex_);
    ApplyResult result;

    const auto path_it = paths_.find(path_id);
    if (path_it == paths_.end()) {
      result.status = ApplyStatus::UnknownPath;
      return result;
    }

    PathRecord& path = path_it->second;
    if (path.has_rgc && !rgc_is_newer(page.report_generation_counter, path.rgc)) {
      result.status = ApplyStatus::StaleReport;
      result.accepted_rgc = path.rgc;
      return result;
    }

    path.rgc = page.report_generation_counter;
    path.has_rgc = true;
    result.accepted_rgc = path.rgc;
    result.status = ApplyStatus::Applied;

    std::unordered_set<NamespaceId> updated_namespaces;
    for (const AnaGroupDescriptor& group : page.groups) {
      for (const NamespaceId namespace_id : group.namespace_ids) {
        path.namespace_states[namespace_id] =
            NamespaceState{group.state, group.ana_group_id, group.change_count};
        updated_namespaces.insert(namespace_id);
      }
    }
    result.updated_namespace_count = updated_namespaces.size();
    result.ready_ios = service_waiters_locked(now_ms);
    return result;
  }

  IoDecision submit(NamespaceId namespace_id, int numa_node,
                    TimeMs now_ms = current_time_ms()) {
    std::lock_guard<std::mutex> lock(mutex_);
    IoId io_id = next_io_id_++;
    while (ios_.find(io_id) != ios_.end()) {
      io_id = next_io_id_++;
    }
    return submit_locked(io_id, namespace_id, numa_node, now_ms);
  }

  IoDecision submit_with_id(IoId io_id, NamespaceId namespace_id, int numa_node,
                            TimeMs now_ms = current_time_ms()) {
    std::lock_guard<std::mutex> lock(mutex_);
    return submit_locked(io_id, namespace_id, numa_node, now_ms);
  }

  IoDecision complete(IoId io_id, std::uint16_t nvme_status,
                      TimeMs now_ms = current_time_ms()) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto io_it = ios_.find(io_id);
    if (io_it == ios_.end()) {
      IoDecision decision;
      decision.action = IoAction::Failed;
      decision.error = IoError::InvalidIoId;
      decision.io_id = io_id;
      decision.nvme_status = nvme_status;
      return decision;
    }

    IoRecord& io = io_it->second;
    if (io.path == kInvalidPathId) {
      waiters_.erase(std::remove(waiters_.begin(), waiters_.end(), io.id),
                     waiters_.end());
      const IoDecision decision = finish_locked(io, IoAction::Failed, IoError::InvalidIoState);
      return decision;
    }

    PathRecord& previous_path = paths_.at(io.path);
    if (previous_path.active_queue_depth > 0U) {
      --previous_path.active_queue_depth;
    }
    const PathId previous_path_id = io.path;
    io.path = kInvalidPathId;

    if (nvme_status == 0U) {
      return finish_locked(io, IoAction::Completed, IoError::None);
    }

    const std::optional<AnaState> degraded_state = ana_state_for_status(nvme_status);
    if (!degraded_state.has_value()) {
      IoDecision decision =
          finish_locked(io, IoAction::Failed, IoError::NonAnaPathError);
      decision.nvme_status = nvme_status;
      return decision;
    }

    degrade_group_locked(previous_path_id, io.nsid, *degraded_state);
    ++io.attempts;
    if (all_paths_persistent_locked(io.nsid)) {
      IoDecision decision =
          finish_locked(io, IoAction::Failed, IoError::AllPathsPersistentLoss);
      decision.nvme_status = nvme_status;
      decision.state = *degraded_state;
      return decision;
    }

    if (io.attempts > max_retries_) {
      IoDecision decision =
          finish_locked(io, IoAction::Failed, IoError::RetryExhausted);
      decision.nvme_status = nvme_status;
      decision.state = *degraded_state;
      return decision;
    }

    const RouteInfo route = select_route_locked(io.nsid, io.numa_node, true);
    if (route.found) {
      return dispatch_locked(io, route);
    }

    IoDecision decision = enqueue_locked(io, now_ms);
    decision.nvme_status = nvme_status;
    decision.state = *degraded_state;
    return decision;
  }

  std::vector<IoDecision> drain(TimeMs now_ms = current_time_ms()) {
    std::lock_guard<std::mutex> lock(mutex_);
    return service_waiters_locked(now_ms);
  }

  RouteInfo select_route(NamespaceId namespace_id, int numa_node) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return select_route_locked(namespace_id, numa_node, false);
  }

  std::optional<AnaState> state(PathId path_id, NamespaceId namespace_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto path_it = paths_.find(path_id);
    if (path_it == paths_.end()) {
      return std::nullopt;
    }
    const auto state_it = path_it->second.namespace_states.find(namespace_id);
    if (state_it == path_it->second.namespace_states.end()) {
      return std::nullopt;
    }
    return state_it->second.state;
  }

  std::optional<std::uint32_t> ana_group(PathId path_id, NamespaceId namespace_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto path_it = paths_.find(path_id);
    if (path_it == paths_.end()) {
      return std::nullopt;
    }
    const auto state_it = path_it->second.namespace_states.find(namespace_id);
    if (state_it == path_it->second.namespace_states.end()) {
      return std::nullopt;
    }
    return state_it->second.ana_group_id;
  }

  std::optional<PathInfo> path_info(PathId path_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto path_it = paths_.find(path_id);
    if (path_it == paths_.end()) {
      return std::nullopt;
    }
    const PathRecord& path = path_it->second;
    PathInfo info;
    info.id = path.config.id;
    info.controller_id = path.config.controller_id;
    info.numa_node = path.config.numa_node;
    info.active_queue_depth = path.active_queue_depth;
    info.report_generation_counter = path.rgc;
    info.has_report_generation_counter = path.has_rgc;
    return info;
  }

  std::size_t requeue_depth() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiters_.size();
  }

  std::size_t in_flight_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t count = 0;
    for (const auto& entry : ios_) {
      if (entry.second.path != kInvalidPathId) {
        ++count;
      }
    }
    return count;
  }

  std::size_t pending_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ios_.size();
  }

 private:
  struct NamespaceState {
    AnaState state{AnaState::Unknown};
    std::uint32_t ana_group_id{0};
    std::uint64_t change_count{0};
  };

  struct PathRecord {
    PathConfig config;
    std::uint64_t rgc{0};
    bool has_rgc{false};
    std::uint32_t active_queue_depth{0};
    std::unordered_map<NamespaceId, NamespaceState> namespace_states;
  };

  struct IoRecord {
    IoId id{0};
    NamespaceId nsid{0};
    int numa_node{-1};
    PathId path{kInvalidPathId};
    std::uint32_t attempts{0};
    TimeMs deadline_ms{0};
    bool queued{false};
  };

  IoDecision submit_locked(IoId io_id, NamespaceId namespace_id, int numa_node,
                           TimeMs now_ms) {
    if (ios_.find(io_id) != ios_.end()) {
      IoDecision decision;
      decision.action = IoAction::Failed;
      decision.error = IoError::DuplicateIoId;
      decision.io_id = io_id;
      decision.nsid = namespace_id;
      return decision;
    }

    const auto paths_it = namespace_paths_.find(namespace_id);
    if (paths_it == namespace_paths_.end() || paths_it->second.empty()) {
      IoDecision decision;
      decision.action = IoAction::Failed;
      decision.error = IoError::NoPathsConfigured;
      decision.io_id = io_id;
      decision.nsid = namespace_id;
      return decision;
    }

    IoRecord record;
    record.id = io_id;
    record.nsid = namespace_id;
    record.numa_node = numa_node;
    const auto inserted = ios_.emplace(io_id, record);
    IoRecord& io = inserted.first->second;

    if (all_paths_persistent_locked(namespace_id)) {
      return finish_locked(io, IoAction::Failed, IoError::AllPathsPersistentLoss);
    }

    const RouteInfo route = select_route_locked(namespace_id, numa_node, true);
    if (route.found) {
      return dispatch_locked(io, route);
    }
    return enqueue_locked(io, now_ms);
  }

  RouteInfo select_route_locked(NamespaceId namespace_id, int numa_node,
                                bool advance_round_robin) const {
    RouteInfo result;
    const auto paths_it = namespace_paths_.find(namespace_id);
    if (paths_it == namespace_paths_.end() || paths_it->second.empty()) {
      return result;
    }

    std::vector<const PathRecord*> optimized;
    std::vector<const PathRecord*> non_optimized;
    optimized.reserve(paths_it->second.size());
    non_optimized.reserve(paths_it->second.size());

    for (const PathId path_id : paths_it->second) {
      const auto path_it = paths_.find(path_id);
      if (path_it == paths_.end()) {
        continue;
      }
      const PathRecord& path = path_it->second;
      const auto state_it = path.namespace_states.find(namespace_id);
      if (state_it == path.namespace_states.end()) {
        continue;
      }
      if (state_it->second.state == AnaState::Optimized) {
        optimized.push_back(&path);
      } else if (state_it->second.state == AnaState::NonOptimized) {
        non_optimized.push_back(&path);
      }
    }

    const std::vector<const PathRecord*>& tier =
        !optimized.empty() ? optimized : non_optimized;
    if (tier.empty()) {
      return result;
    }

    std::uint32_t minimum_distance = std::numeric_limits<std::uint32_t>::max();
    for (const PathRecord* path : tier) {
      const std::uint32_t distance = numa_distance_locked(numa_node, path->config.numa_node);
      minimum_distance = std::min(minimum_distance, distance);
    }

    std::uint32_t minimum_depth = std::numeric_limits<std::uint32_t>::max();
    for (const PathRecord* path : tier) {
      if (numa_distance_locked(numa_node, path->config.numa_node) == minimum_distance) {
        minimum_depth = std::min(minimum_depth, path->active_queue_depth);
      }
    }

    std::vector<const PathRecord*> candidates;
    for (const PathRecord* path : tier) {
      if (numa_distance_locked(numa_node, path->config.numa_node) == minimum_distance &&
          path->active_queue_depth == minimum_depth) {
        candidates.push_back(path);
      }
    }

    std::size_t selected_index = 0;
    if (advance_round_robin && candidates.size() > 1U) {
      const std::uint64_t slot =
          round_robin_cursor_ % static_cast<std::uint64_t>(candidates.size());
      selected_index = static_cast<std::size_t>(slot);
      ++round_robin_cursor_;
    }

    const PathRecord& selected = *candidates[selected_index];
    const auto state_it = selected.namespace_states.find(namespace_id);
    if (state_it == selected.namespace_states.end()) {
      return result;
    }

    result.found = true;
    result.path = selected.config.id;
    result.state = state_it->second.state;
    result.numa_distance = minimum_distance;
    result.queue_depth = selected.active_queue_depth;
    return result;
  }

  std::uint32_t numa_distance_locked(int from_node, int to_node) const noexcept {
    if (from_node < 0 || to_node < 0) {
      return 1U;
    }
    if (from_node == to_node) {
      return 0U;
    }
    const auto distance_it = numa_distances_.find({from_node, to_node});
    if (distance_it != numa_distances_.end()) {
      return distance_it->second;
    }
    return 1U;
  }

  bool all_paths_persistent_locked(NamespaceId namespace_id) const {
    const auto paths_it = namespace_paths_.find(namespace_id);
    if (paths_it == namespace_paths_.end() || paths_it->second.empty()) {
      return false;
    }

    bool checked = false;
    for (const PathId path_id : paths_it->second) {
      const auto path_it = paths_.find(path_id);
      if (path_it == paths_.end()) {
        return false;
      }
      const auto state_it = path_it->second.namespace_states.find(namespace_id);
      if (state_it == path_it->second.namespace_states.end() ||
          state_it->second.state == AnaState::Unknown) {
        return false;
      }
      if (state_it->second.state != AnaState::PersistentLoss) {
        return false;
      }
      checked = true;
    }
    return checked;
  }

  void degrade_group_locked(PathId path_id, NamespaceId namespace_id, AnaState state) {
    const auto path_it = paths_.find(path_id);
    if (path_it == paths_.end()) {
      return;
    }
    PathRecord& path = path_it->second;
    const auto state_it = path.namespace_states.find(namespace_id);
    if (state_it == path.namespace_states.end()) {
      path.namespace_states[namespace_id] = NamespaceState{state, 0U, 0U};
      return;
    }

    const std::uint32_t group_id = state_it->second.ana_group_id;
    for (auto& entry : path.namespace_states) {
      if (entry.second.ana_group_id != group_id) {
        continue;
      }
      if (state_severity(entry.second.state) < state_severity(state)) {
        entry.second.state = state;
      }
    }
  }

  static std::uint8_t state_severity(AnaState state) noexcept {
    switch (state) {
      case AnaState::Optimized:
        return 0U;
      case AnaState::NonOptimized:
        return 1U;
      case AnaState::Change:
        return 2U;
      case AnaState::Inaccessible:
        return 3U;
      case AnaState::PersistentLoss:
        return 4U;
      case AnaState::Unknown:
        return 0U;
    }
    return 0U;
  }

  IoDecision dispatch_locked(IoRecord& io, const RouteInfo& route) {
    const auto path_it = paths_.find(route.path);
    if (path_it == paths_.end()) {
      return finish_locked(io, IoAction::Failed, IoError::NoPathsConfigured);
    }
    io.path = route.path;
    io.queued = false;
    io.deadline_ms = 0;
    ++path_it->second.active_queue_depth;

    IoDecision decision;
    decision.action = IoAction::Dispatched;
    decision.io_id = io.id;
    decision.nsid = io.nsid;
    decision.path = route.path;
    decision.state = route.state;
    decision.attempts = io.attempts;
    return decision;
  }

  IoDecision enqueue_locked(IoRecord& io, TimeMs now_ms) {
    if (!has_namespace_paths_locked(io.nsid)) {
      return finish_locked(io, IoAction::Failed, IoError::NoPathsConfigured);
    }
    if (all_paths_persistent_locked(io.nsid)) {
      return finish_locked(io, IoAction::Failed, IoError::AllPathsPersistentLoss);
    }
    io.path = kInvalidPathId;
    io.queued = true;
    io.deadline_ms = saturating_add(now_ms, anatt_ms_);
    waiters_.push_back(io.id);

    IoDecision decision;
    decision.action = IoAction::Requeued;
    decision.io_id = io.id;
    decision.nsid = io.nsid;
    decision.attempts = io.attempts;
    decision.deadline_ms = io.deadline_ms;
    return decision;
  }

  IoDecision finish_locked(IoRecord& io, IoAction action, IoError error) {
    IoDecision decision;
    decision.action = action;
    decision.error = error;
    decision.io_id = io.id;
    decision.nsid = io.nsid;
    decision.path = io.path;
    decision.attempts = io.attempts;
    ios_.erase(io.id);
    return decision;
  }

  std::vector<IoDecision> service_waiters_locked(TimeMs now_ms) {
    std::vector<IoDecision> decisions;
    std::deque<IoId> pending;
    pending.swap(waiters_);

    for (const IoId io_id : pending) {
      const auto io_it = ios_.find(io_id);
      if (io_it == ios_.end()) {
        continue;
      }
      IoRecord& io = io_it->second;
      io.queued = false;

      if (!has_namespace_paths_locked(io.nsid)) {
        decisions.push_back(
            finish_locked(io, IoAction::Failed, IoError::NoPathsConfigured));
        continue;
      }
      if (all_paths_persistent_locked(io.nsid)) {
        decisions.push_back(
            finish_locked(io, IoAction::Failed, IoError::AllPathsPersistentLoss));
        continue;
      }
      if (now_ms > io.deadline_ms) {
        decisions.push_back(finish_locked(io, IoAction::Failed, IoError::AnattTimeout));
        continue;
      }

      const RouteInfo route = select_route_locked(io.nsid, io.numa_node, true);
      if (route.found) {
        decisions.push_back(dispatch_locked(io, route));
        continue;
      }

      io.queued = true;
      waiters_.push_back(io.id);
    }
    return decisions;
  }

  static TimeMs saturating_add(TimeMs left, TimeMs right) noexcept {
    if (right > 0 && left > std::numeric_limits<TimeMs>::max() - right) {
      return std::numeric_limits<TimeMs>::max();
    }
    return left + right;
  }

  bool has_namespace_paths_locked(NamespaceId namespace_id) const {
    const auto paths_it = namespace_paths_.find(namespace_id);
    return paths_it != namespace_paths_.end() && !paths_it->second.empty();
  }

  mutable std::mutex mutex_;
  std::uint32_t max_retries_{3};
  TimeMs anatt_ms_{60000};
  std::unordered_map<PathId, PathRecord> paths_;
  std::unordered_map<NamespaceId, std::vector<PathId>> namespace_paths_;
  std::map<std::pair<int, int>, std::uint32_t> numa_distances_;
  std::unordered_map<IoId, IoRecord> ios_;
  std::deque<IoId> waiters_;
  IoId next_io_id_{1};
  mutable std::uint64_t round_robin_cursor_{0};
};

}  // namespace nvme_ana

#endif  // NVME_ANA_HPP
