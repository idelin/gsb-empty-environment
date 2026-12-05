// SPDX-License-Identifier: MIT
//
// Header-only, C++20, standard-library-only simulation of the FreeBSD
// hierarchical prison lifecycle and isolation policy.

#ifndef GSB_JAIL_TREE_HPP
#define GSB_JAIL_TREE_HPP

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gsb::jail {

using Jid = int;
using AllowMask = std::uint64_t;
using ProcessId = std::int64_t;

inline constexpr Jid kRootJid = 0;
inline constexpr std::uint64_t kUnlimitedChildren =
    std::numeric_limits<std::uint64_t>::max();

// FreeBSD-compatible file flag values used by the securelevel gates.
inline constexpr std::uint32_t kSfArchived = 0x00010000U;
inline constexpr std::uint32_t kSfImmutable = 0x00020000U;
inline constexpr std::uint32_t kSfAppend = 0x00040000U;
inline constexpr std::uint32_t kSfNoUnlink = 0x00100000U;
inline constexpr std::uint32_t kSfSnapshot = 0x00200000U;

enum class AllowBit : AllowMask {
  set_hostname = 1ULL << 0,
  sysvipc = 1ULL << 1,
  raw_sockets = 1ULL << 2,
  chflags = 1ULL << 3,
  mount = 1ULL << 4,
  mount_devfs = 1ULL << 5,
  mount_nullfs = 1ULL << 6,
  quotas = 1ULL << 7,
  mlock = 1ULL << 8,
  reserved_ports = 1ULL << 9,
};

inline constexpr AllowMask kAllAllowBits =
    static_cast<AllowMask>(AllowBit::set_hostname) |
    static_cast<AllowMask>(AllowBit::sysvipc) |
    static_cast<AllowMask>(AllowBit::raw_sockets) |
    static_cast<AllowMask>(AllowBit::chflags) |
    static_cast<AllowMask>(AllowBit::mount) |
    static_cast<AllowMask>(AllowBit::mount_devfs) |
    static_cast<AllowMask>(AllowBit::mount_nullfs) |
    static_cast<AllowMask>(AllowBit::quotas) |
    static_cast<AllowMask>(AllowBit::mlock) |
    static_cast<AllowMask>(AllowBit::reserved_ports);

inline constexpr AllowMask kMountSubBits =
    static_cast<AllowMask>(AllowBit::mount_devfs) |
    static_cast<AllowMask>(AllowBit::mount_nullfs);

inline constexpr std::uint32_t kImmutableProtectionBits =
    kSfImmutable | kSfAppend;

[[nodiscard]] inline constexpr bool has_allow(AllowMask mask,
                                              AllowBit bit) {
  return (mask & static_cast<AllowMask>(bit)) != 0;
}

[[nodiscard]] inline constexpr bool valid_securelevel(int level) {
  return level >= -1 && level <= 3;
}

[[nodiscard]] inline std::error_code permission_error() {
  return std::error_code(EPERM, std::generic_category());
}

[[nodiscard]] inline std::error_code invalid_argument_error() {
  return std::error_code(EINVAL, std::generic_category());
}

[[nodiscard]] inline std::error_code no_such_jail_error() {
  return std::error_code(ENOENT, std::generic_category());
}

[[nodiscard]] inline std::error_code already_exists_error() {
  return std::error_code(EEXIST, std::generic_category());
}

[[nodiscard]] inline std::error_code children_limit_error() {
  return std::error_code(EDQUOT, std::generic_category());
}

[[nodiscard]] inline std::error_code busy_error() {
  return std::error_code(EBUSY, std::generic_category());
}

enum class JailSetOperation {
  create,  // jail_set(JAIL_CREATE)
  update,  // jail_set(JAIL_UPDATE)
};

struct ChildrenAccounting {
  // Maximum number of descendants (direct and indirect), not direct children.
  std::uint64_t max = 0;
  std::uint64_t cur = 0;
};

// Simulation counterpart of FreeBSD's struct prison.
struct Prison {
  Jid jid = kRootJid;
  Jid parent_jid = kRootJid;
  std::string pr_path;
  ChildrenAccounting children;
  int pr_securelevel = 0;
  AllowMask pr_allow = 0;
};

struct CreateJailRequest {
  // nullopt means allocate the next unique non-zero JID.
  std::optional<Jid> jid;
  Jid parent_jid = kRootJid;
  std::string pr_path;
  int pr_securelevel = 0;
  AllowMask pr_allow = 0;
  std::uint64_t children_max = 0;
};

struct UpdateJailRequest {
  std::optional<int> pr_securelevel;
  std::optional<AllowMask> pr_allow;
  std::optional<std::uint64_t> children_max;
  std::optional<std::string> pr_path;
};

struct JailConfig {
  Jid jid = 0;
  Jid parent_jid = kRootJid;
  std::string pr_path;
  int pr_securelevel = 0;
  AllowMask pr_allow = 0;
  std::uint64_t children_max = 0;

  // For JAIL_UPDATE, only fields whose selector is enabled are modified.
  bool update_securelevel = false;
  bool update_allow = false;
  bool update_children_max = false;
  bool update_path = false;
};

struct JailTreeOptions {
  int root_securelevel = 0;
  AllowMask root_allow = kAllAllowBits;
  std::uint64_t root_children_max = kUnlimitedChildren;
  std::string root_path = "/";
};

[[nodiscard]] inline std::string normalize_lexical_path(
    std::string_view path) {
  if (path.empty()) {
    return {};
  }

  std::vector<std::string_view> components;
  const bool absolute = path.front() == '/';
  std::size_t i = 0;
  while (i < path.size()) {
    if (path[i] == '/') {
      ++i;
      continue;
    }
    const std::size_t begin = i;
    while (i < path.size() && path[i] != '/') {
      ++i;
    }
    components.push_back(path.substr(begin, i - begin));
  }

  std::vector<std::string> stack;
  if (absolute) {
    stack.reserve(components.size());
  }

  for (const std::string_view component : components) {
    if (component == ".") {
      continue;
    }
    if (component == "..") {
      if (!stack.empty() && stack.back() != "..") {
        stack.pop_back();
      } else if (!absolute) {
        stack.emplace_back("..");
      }
      // A leading ".." in an absolute path is anchored at the root.
      continue;
    }
    stack.emplace_back(component);
  }

  std::string result;
  if (absolute) {
    result.push_back('/');
  }
  for (std::size_t index = 0; index < stack.size(); ++index) {
    if (index != 0) {
      result.push_back('/');
    }
    result += stack[index];
  }
  if (absolute && result.empty()) {
    result = "/";
  }
  return result;
}

[[nodiscard]] inline bool is_path_within(std::string_view root,
                                         std::string_view candidate) {
  const std::string normalized_root = normalize_lexical_path(root);
  const std::string normalized_candidate = normalize_lexical_path(candidate);
  if (normalized_root.empty() || normalized_candidate.empty()) {
    return false;
  }
  if (normalized_candidate == normalized_root) {
    return true;
  }
  const std::string prefix =
      normalized_root == "/" ? std::string{"/"} : normalized_root + "/";
  return normalized_candidate.size() > prefix.size() &&
         normalized_candidate.compare(0, prefix.size(), prefix) == 0;
}

// Resolve an untrusted path as seen inside a Jail root.  An absolute virtual
// path such as "/../etc" is joined under pr_path before normalization.
[[nodiscard]] inline std::string resolve_jail_relative_path(
    std::string_view jail_root, std::string_view requested_path) {
  const std::string root = normalize_lexical_path(jail_root);
  if (root.empty()) {
    return {};
  }

  std::string joined;
  if (requested_path.empty()) {
    joined = root;
  } else if (requested_path.front() == '/') {
    joined = root;
    if (root != "/") {
      joined.push_back('/');
    }
    joined.append(requested_path.substr(1));
  } else {
    joined = root;
    if (root != "/") {
      joined.push_back('/');
    }
    joined.append(requested_path);
  }
  return normalize_lexical_path(joined);
}

class JailTree {
public:
  explicit JailTree(JailTreeOptions options = {}) {
    if (!valid_securelevel(options.root_securelevel)) {
      throw std::invalid_argument("invalid prison0 securelevel");
    }
    const std::string normalized_root_path =
        normalize_lexical_path(options.root_path);
    if (normalized_root_path.empty() ||
        normalized_root_path.front() != '/') {
      throw std::invalid_argument("prison0 path must be absolute");
    }
    if ((options.root_allow & ~kAllAllowBits) != 0) {
      throw std::invalid_argument("unknown prison0 allow bits");
    }

    Prison root;
    root.jid = kRootJid;
    root.parent_jid = kRootJid;
    root.pr_path = normalized_root_path;
    root.children.max = options.root_children_max;
    root.children.cur = 0;
    root.pr_securelevel = options.root_securelevel;
    root.pr_allow = options.root_allow;
    prisons_.emplace(kRootJid, std::move(root));
  }

  JailTree(const JailTree&) = delete;
  JailTree& operator=(const JailTree&) = delete;
  JailTree(JailTree&&) = delete;
  JailTree& operator=(JailTree&&) = delete;

  // jail_set(JAIL_CREATE | JAIL_UPDATE).  For create, config.jid is either
  // an explicit non-zero JID or 0 for automatic allocation; on success it is
  // replaced with the assigned JID.
  [[nodiscard]] std::error_code jail_set(JailSetOperation operation,
                                         JailConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (operation == JailSetOperation::create) {
      return create_locked(config);
    }
    if (config.jid == kRootJid) {
      return update_root_locked(config);
    }
    UpdateJailRequest update;
    if (config.update_securelevel) {
      update.pr_securelevel = config.pr_securelevel;
    }
    if (config.update_allow) {
      update.pr_allow = config.pr_allow;
    }
    if (config.update_children_max) {
      update.children_max = config.children_max;
    }
    if (config.update_path) {
      update.pr_path = config.pr_path;
    }
    return update_jail_locked(config.jid, update);
  }

  [[nodiscard]] std::error_code create_jail(const CreateJailRequest& request,
                                            Jid& assigned_jid) {
    std::lock_guard<std::mutex> lock(mutex_);
    JailConfig config;
    config.jid = request.jid.value_or(0);
    config.parent_jid = request.parent_jid;
    config.pr_path = request.pr_path;
    config.pr_securelevel = request.pr_securelevel;
    config.pr_allow = request.pr_allow;
    config.children_max = request.children_max;
    const std::error_code error = create_locked(config);
    if (!error) {
      assigned_jid = config.jid;
    }
    return error;
  }

  [[nodiscard]] std::error_code update_jail(Jid jid,
                                             const UpdateJailRequest& update) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (jid == kRootJid) {
      return update_root_locked_with_request(update);
    }
    return update_jail_locked(jid, update);
  }

  // Explicit securelevel transition.  caller_uid is accepted to model the
  // kernel authorization boundary: UID 0 has no override for this monotonic
  // lock.
  [[nodiscard]] std::error_code change_securelevel(Jid jid,
                                                   int requested_level,
                                                   int caller_uid = 0) {
    (void)caller_uid;
    return update_jail(jid, UpdateJailRequest{.pr_securelevel = requested_level});
  }

  // Reclaim a leaf Prison.  The target must have no registered live process
  // and no existing child Prison.  Quota counters on every ancestor are
  // decremented only after all preconditions and the full chain are valid.
  [[nodiscard]] std::error_code destroy_jail(Jid jid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (jid == kRootJid) {
      return permission_error();
    }
    Prison* target = find_prison_locked(jid);
    if (target == nullptr) {
      return no_such_jail_error();
    }
    if (process_count_locked(jid) != 0) {
      return busy_error();
    }
    if (!child_jails_locked(jid).empty()) {
      return busy_error();
    }

    const std::vector<Jid> chain = ancestor_chain_locked(jid);
    if (chain.size() < 2 || chain.back() != jid) {
      return no_such_jail_error();
    }
    // chain is root, ..., parent, jid.  Only root through parent own quota
    // counters for this descendant creation.
    for (std::size_t index = 0; index + 1 < chain.size(); ++index) {
      const Prison* ancestor = find_prison_locked(chain[index]);
      if (ancestor == nullptr || ancestor->children.cur == 0) {
        return busy_error();
      }
    }

    prisons_.erase(jid);
    for (std::size_t index = 0; index + 1 < chain.size(); ++index) {
      Prison* ancestor = find_prison_locked(chain[index]);
      if (ancestor != nullptr && ancestor->children.cur > 0) {
        --ancestor->children.cur;
      }
    }
    return {};
  }

  [[nodiscard]] bool exists(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return prisons_.find(jid) != prisons_.end();
  }

  [[nodiscard]] std::optional<Prison> prison(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Prison* result = find_prison_locked(jid);
    if (result == nullptr) {
      return std::nullopt;
    }
    return *result;
  }

  [[nodiscard]] std::vector<Jid> jids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Jid> result;
    result.reserve(prisons_.size());
    for (const auto& [jid, prison] : prisons_) {
      result.push_back(jid);
    }
    std::sort(result.begin(), result.end());
    return result;
  }

  // Returns [root, ..., parent, jid].
  [[nodiscard]] std::vector<Jid> ancestor_chain(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ancestor_chain_locked(jid);
  }

  [[nodiscard]] std::vector<Jid> child_jails(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return child_jails_locked(jid);
  }

  [[nodiscard]] std::vector<Jid> descendant_jails(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return descendant_jails_locked(jid);
  }

  // cred_prison may operate on target_prison when it is the same Prison or
  // a strict ancestor in the tree.  Siblings and descendants cannot address
  // their ancestors.
  [[nodiscard]] bool prison_check(Jid cred_prison,
                                  Jid target_prison) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (find_prison_locked(cred_prison) == nullptr ||
        find_prison_locked(target_prison) == nullptr) {
      return false;
    }
    const std::vector<Jid> chain = ancestor_chain_locked(target_prison);
    return std::find(chain.begin(), chain.end(), cred_prison) != chain.end();
  }

  [[nodiscard]] bool is_allowed(Jid jid, AllowBit bit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return has_allow(effective_allow_locked(jid), bit);
  }

  // Intersection of pr_allow along root-to-jid.  An ancestor's later revoke
  // therefore suppresses every descendant's effective capability even if the
  // descendant's stored request still contains the bit.
  [[nodiscard]] AllowMask effective_allow(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return effective_allow_locked(jid);
  }

  [[nodiscard]] int effective_securelevel(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return effective_securelevel_locked(jid);
  }

  [[nodiscard]] std::error_code resolve_jail_path(
      Jid jid, std::string_view requested_path,
      std::string& canonical) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const Prison* jail = find_prison_locked(jid);
    if (jail == nullptr) {
      return no_such_jail_error();
    }
    canonical = resolve_jail_relative_path(jail->pr_path, requested_path);
    if (canonical.empty() || !is_path_within(jail->pr_path, canonical)) {
      canonical.clear();
      return permission_error();
    }
    return {};
  }

  [[nodiscard]] std::error_code check_signal(Jid credential,
                                            Jid target) const {
    return prison_check(credential, target) ? std::error_code{}
                                           : permission_error();
  }

  [[nodiscard]] std::error_code check_ptrace(Jid credential,
                                             Jid target) const {
    return prison_check(credential, target) ? std::error_code{}
                                           : permission_error();
  }

  [[nodiscard]] std::error_code check_cross_jail_path(
      Jid credential, Jid target, std::string_view path) const {
    if (auto error = check_ptrace(credential, target); error) {
      return error;
    }
    std::string canonical;
    return resolve_jail_path(target, path, canonical);
  }

  // Securelevel behavior gates.  These pure predicates encode the specified
  // thresholds independently of a particular Jail.
  [[nodiscard]] static bool immutable_flag_clear_blocked(
      int securelevel, std::uint32_t current_flags,
      std::uint32_t new_flags) {
    if (securelevel < 1) {
      return false;
    }
    const std::uint32_t protected_now = current_flags & kImmutableProtectionBits;
    const std::uint32_t protected_after = new_flags & kImmutableProtectionBits;
    return (protected_now & ~protected_after) != 0;
  }

  [[nodiscard]] std::error_code check_clear_immutable_flags(
      Jid jid, std::uint32_t current_flags,
      std::uint32_t new_flags) const {
    if (!exists(jid)) {
      return no_such_jail_error();
    }
    const int level = effective_securelevel(jid);
    if (immutable_flag_clear_blocked(level, current_flags, new_flags)) {
      return permission_error();
    }
    return {};
  }

  [[nodiscard]] static bool bare_device_write_blocked(int securelevel) {
    return securelevel >= 1;
  }

  [[nodiscard]] std::error_code check_bare_device_write(Jid jid) const {
    if (!exists(jid)) {
      return no_such_jail_error();
    }
    return bare_device_write_blocked(effective_securelevel(jid))
               ? permission_error()
               : std::error_code{};
  }

  [[nodiscard]] static bool mount_operation_blocked(int securelevel) {
    return securelevel >= 2;
  }

  [[nodiscard]] std::error_code check_mount(
      Jid jid, AllowBit filesystem_capability = AllowBit::mount) const {
    if (!exists(jid)) {
      return no_such_jail_error();
    }
    if (mount_operation_blocked(effective_securelevel(jid))) {
      return permission_error();
    }
    if (!is_allowed(jid, AllowBit::mount) ||
        !is_allowed(jid, filesystem_capability)) {
      return permission_error();
    }
    return {};
  }

  [[nodiscard]] std::error_code check_unmount(Jid jid) const {
    if (!exists(jid)) {
      return no_such_jail_error();
    }
    if (mount_operation_blocked(effective_securelevel(jid))) {
      return permission_error();
    }
    if (!is_allowed(jid, AllowBit::mount)) {
      return permission_error();
    }
    return {};
  }

  [[nodiscard]] static bool firewall_change_blocked(int securelevel) {
    return securelevel >= 3;
  }

  [[nodiscard]] std::error_code check_firewall_change(Jid jid) const {
    if (!exists(jid)) {
      return no_such_jail_error();
    }
    return firewall_change_blocked(effective_securelevel(jid))
               ? permission_error()
               : std::error_code{};
  }

  [[nodiscard]] std::error_code register_process(ProcessId pid, Jid jid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (find_prison_locked(jid) == nullptr) {
      return no_such_jail_error();
    }
    if (processes_.find(pid) != processes_.end()) {
      return already_exists_error();
    }
    processes_.emplace(pid, jid);
    return {};
  }

  [[nodiscard]] std::error_code unregister_process(ProcessId pid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (processes_.erase(pid) == 0) {
      return no_such_jail_error();
    }
    return {};
  }

  [[nodiscard]] std::uint64_t process_count(Jid jid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return process_count_locked(jid);
  }

  // Visible PIDs for cred are the cred Jail itself plus all descendants,
  // exactly the set for which prison_check(cred, target) is true.
  [[nodiscard]] std::vector<ProcessId> visible_processes(Jid credential) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (find_prison_locked(credential) == nullptr) {
      return {};
    }
    const std::vector<Jid> targets = descendant_jails_locked(credential);
    std::unordered_set<Jid> visible;
    visible.insert(credential);
    visible.insert(targets.begin(), targets.end());

    std::vector<ProcessId> result;
    for (const auto& [pid, jail] : processes_) {
      if (visible.find(jail) != visible.end()) {
        result.push_back(pid);
      }
    }
    std::sort(result.begin(), result.end());
    return result;
  }

private:
  const Prison* find_prison_locked(Jid jid) const {
    const auto iterator = prisons_.find(jid);
    return iterator == prisons_.end() ? nullptr : &iterator->second;
  }

  Prison* find_prison_locked(Jid jid) {
    const auto iterator = prisons_.find(jid);
    return iterator == prisons_.end() ? nullptr : &iterator->second;
  }

  std::vector<Jid> ancestor_chain_locked(Jid jid) const {
    std::vector<Jid> chain;
    Jid current = jid;
    std::unordered_set<Jid> visited;
    while (true) {
      const Prison* prison = find_prison_locked(current);
      if (prison == nullptr || !visited.insert(current).second) {
        return {};
      }
      chain.push_back(current);
      if (current == kRootJid) {
        std::reverse(chain.begin(), chain.end());
        return chain;
      }
      current = prison->parent_jid;
    }
  }

  std::vector<Jid> child_jails_locked(Jid parent) const {
    std::vector<Jid> result;
    for (const auto& [jid, prison] : prisons_) {
      if (prison.parent_jid == parent && jid != kRootJid) {
        result.push_back(jid);
      }
    }
    std::sort(result.begin(), result.end());
    return result;
  }

  std::vector<Jid> descendant_jails_locked(Jid root) const {
    std::vector<Jid> result;
    std::vector<Jid> frontier = child_jails_locked(root);
    while (!frontier.empty()) {
      const Jid current = frontier.back();
      frontier.pop_back();
      result.push_back(current);
      const std::vector<Jid> children = child_jails_locked(current);
      frontier.insert(frontier.end(), children.begin(), children.end());
    }
    std::sort(result.begin(), result.end());
    return result;
  }

  std::uint64_t process_count_locked(Jid jid) const {
    std::uint64_t count = 0;
    for (const auto& [pid, owner] : processes_) {
      if (owner == jid) {
        ++count;
      }
    }
    return count;
  }

  AllowMask effective_allow_locked(Jid jid) const {
    const std::vector<Jid> chain = ancestor_chain_locked(jid);
    if (chain.empty()) {
      return 0;
    }
    AllowMask effective = kAllAllowBits;
    for (Jid ancestor : chain) {
      effective &= find_prison_locked(ancestor)->pr_allow;
    }
    return effective;
  }

  int effective_securelevel_locked(Jid jid) const {
    const std::vector<Jid> chain = ancestor_chain_locked(jid);
    if (chain.empty()) {
      return 0;
    }
    int effective = std::numeric_limits<int>::min();
    for (Jid ancestor : chain) {
      effective = std::max(effective,
                           find_prison_locked(ancestor)->pr_securelevel);
    }
    return effective;
  }

  static std::error_code validate_allow_subset(AllowMask requested,
                                               AllowMask granted) {
    if ((requested & ~kAllAllowBits) != 0) {
      return invalid_argument_error();
    }
    if ((requested & ~granted) != 0) {
      return permission_error();
    }
    if (!has_allow(requested, AllowBit::mount) &&
        (requested & kMountSubBits) != 0) {
      return permission_error();
    }
    return {};
  }

  std::error_code validate_create_config_locked(const JailConfig& config,
                                                Jid& assigned) {
    if (!valid_securelevel(config.pr_securelevel)) {
      return invalid_argument_error();
    }

    const std::string normalized_path =
        normalize_lexical_path(config.pr_path);
    if (normalized_path.empty() || normalized_path.front() != '/') {
      return invalid_argument_error();
    }

    const Prison* parent = find_prison_locked(config.parent_jid);
    if (parent == nullptr) {
      return no_such_jail_error();
    }

    Jid requested_jid = config.jid;
    if (requested_jid == 0) {
      requested_jid = next_jid_;
      while (prisons_.find(requested_jid) != prisons_.end()) {
        ++requested_jid;
      }
    } else if (requested_jid == kRootJid ||
               prisons_.find(requested_jid) != prisons_.end()) {
      return already_exists_error();
    }
    assigned = requested_jid;

    // Every existing ancestor must still have quota for one more descendant.
    const std::vector<Jid> ancestors =
        ancestor_chain_locked(config.parent_jid);
    for (Jid ancestor_jid : ancestors) {
      const Prison* ancestor = find_prison_locked(ancestor_jid);
      if (ancestor == nullptr ||
          ancestor->children.cur >= ancestor->children.max) {
        return children_limit_error();
      }
    }

    // The request must fit the parent's currently effective grant.  This is
    // stricter than merely comparing stored masks and prevents a child from
    // inheriting a bit already suppressed by an ancestor revoke.
    const AllowMask parent_effective =
        effective_allow_locked(config.parent_jid);
    if (auto error =
            validate_allow_subset(config.pr_allow, parent_effective);
        error) {
      return error;
    }

    const int parent_effective_level =
        effective_securelevel_locked(config.parent_jid);
    if (config.pr_securelevel < parent_effective_level) {
      return permission_error();
    }

    return {};
  }

  std::error_code create_locked(JailConfig& config) {
    Jid assigned = 0;
    if (auto error = validate_create_config_locked(config, assigned); error) {
      return error;
    }

    const std::string normalized_path =
        normalize_lexical_path(config.pr_path);
    Prison child;
    child.jid = assigned;
    child.parent_jid = config.parent_jid;
    child.pr_path = normalized_path;
    child.children.max = config.children_max;
    child.children.cur = 0;
    child.pr_securelevel = config.pr_securelevel;
    child.pr_allow = config.pr_allow;

    // Validation completed before map or counter mutation.  The chain is
    // incremented as one logical creation transaction.
    prisons_.emplace(assigned, std::move(child));
    const std::vector<Jid> ancestors =
        ancestor_chain_locked(config.parent_jid);
    for (Jid ancestor_jid : ancestors) {
      Prison* ancestor = find_prison_locked(ancestor_jid);
      if (ancestor != nullptr) {
        ++ancestor->children.cur;
      }
    }

    if (config.jid == 0) {
      next_jid_ = assigned + 1;
    } else {
      next_jid_ = std::max(next_jid_, assigned + 1);
    }
    config.jid = assigned;
    return {};
  }

  std::error_code update_root_locked(const JailConfig& config) {
    UpdateJailRequest update;
    if (config.update_securelevel) {
      update.pr_securelevel = config.pr_securelevel;
    }
    if (config.update_allow) {
      update.pr_allow = config.pr_allow;
    }
    if (config.update_children_max) {
      update.children_max = config.children_max;
    }
    if (config.update_path) {
      update.pr_path = config.pr_path;
    }
    return update_root_locked_with_request(update);
  }

  std::error_code update_root_locked_with_request(
      const UpdateJailRequest& update) {
    Prison* root = find_prison_locked(kRootJid);
    if (root == nullptr) {
      return no_such_jail_error();
    }

    if (update.pr_path.has_value()) {
      const std::string normalized =
          normalize_lexical_path(*update.pr_path);
      if (normalized.empty() || normalized.front() != '/') {
        return invalid_argument_error();
      }
      root->pr_path = normalized;
    }

    if (update.children_max.has_value()) {
      if (*update.children_max < root->children.cur) {
        return invalid_argument_error();
      }
      root->children.max = *update.children_max;
    }

    if (update.pr_allow.has_value()) {
      if ((*update.pr_allow & ~kAllAllowBits) != 0) {
        return invalid_argument_error();
      }
      // Root is the global environment.  Descendants are suppressed by
      // effective-mask intersection after any narrowing update.
      root->pr_allow = *update.pr_allow;
    }

    if (update.pr_securelevel.has_value()) {
      const int requested = *update.pr_securelevel;
      if (!valid_securelevel(requested)) {
        return invalid_argument_error();
      }
      if (requested < root->pr_securelevel) {
        return permission_error();
      }
      root->pr_securelevel = requested;
    }
    return {};
  }

  std::error_code update_jail_locked(Jid jid,
                                     const UpdateJailRequest& update) {
    Prison* jail = find_prison_locked(jid);
    if (jail == nullptr) {
      return no_such_jail_error();
    }

    if (update.pr_path.has_value()) {
      const std::string normalized =
          normalize_lexical_path(*update.pr_path);
      if (normalized.empty() || normalized.front() != '/') {
        return invalid_argument_error();
      }
      jail->pr_path = normalized;
    }

    if (update.children_max.has_value()) {
      if (*update.children_max < jail->children.cur) {
        return invalid_argument_error();
      }
      jail->children.max = *update.children_max;
    }

    if (update.pr_allow.has_value()) {
      const AllowMask requested = *update.pr_allow;
      const Prison* parent = find_prison_locked(jail->parent_jid);
      if (parent == nullptr) {
        return no_such_jail_error();
      }
      // A Jail cannot acquire a capability suppressed by any ancestor.
      const AllowMask granted =
          effective_allow_locked(jail->parent_jid);
      if (auto error = validate_allow_subset(requested, granted); error) {
        return error;
      }
      jail->pr_allow = requested;
    }

    if (update.pr_securelevel.has_value()) {
      const int requested = *update.pr_securelevel;
      if (!valid_securelevel(requested)) {
        return invalid_argument_error();
      }
      if (requested < jail->pr_securelevel) {
        return permission_error();
      }
      const int parent_floor =
          effective_securelevel_locked(jail->parent_jid);
      if (requested < parent_floor) {
        return permission_error();
      }
      jail->pr_securelevel = requested;
    }

    return {};
  }

  mutable std::mutex mutex_;
  std::unordered_map<Jid, Prison> prisons_;
  std::unordered_map<ProcessId, Jid> processes_;
  Jid next_jid_ = 1;
};

// Convenience verdict for resolved records.  It answers self/direct-parent
// relation; use JailTree::prison_check or the tree overload for indirect
// ancestry.
[[nodiscard]] inline bool prison_check(const Prison& cred_prison,
                                       const Prison& target_prison) noexcept {
  if (cred_prison.jid == target_prison.jid) {
    return true;
  }
  return target_prison.parent_jid == cred_prison.jid;
}

[[nodiscard]] inline bool prison_check(const JailTree& tree,
                                       Jid cred_prison,
                                       Jid target_prison) {
  return tree.prison_check(cred_prison, target_prison);
}

}  // namespace gsb::jail

namespace gsb::jail {

using prison = Prison;
using jail_tree = JailTree;

// C-style errno facade matching jail_set(JAIL_CREATE/JAIL_UPDATE).
// Returns 0 on success and a POSIX errno value on failure.
[[nodiscard]] inline int jail_set(JailTree& tree,
                                  JailSetOperation operation,
                                  JailConfig& config) {
  return tree.jail_set(operation, config).value();
}

}  // namespace gsb::jail

#endif  // GSB_JAIL_TREE_HPP
