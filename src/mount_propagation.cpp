#include "mount_propagation/mount_propagation.hpp"

#include <algorithm>
#include <functional>
#include <sstream>
#include <utility>

namespace mountprop {
namespace {

bool is_shared_group(PeerGroupId group) { return group != kNoPeerGroup; }

std::string trim_slashes(std::string_view input) {
  std::size_t begin = 0;
  std::size_t end = input.size();
  while (begin < end && input[begin] == '/') {
    ++begin;
  }
  while (end > begin && input[end - 1] == '/') {
    --end;
  }

  std::string result;
  result.reserve(end - begin);
  bool previous_slash = false;
  for (std::size_t i = begin; i < end; ++i) {
    const char ch = input[i];
    if (ch == '/') {
      if (!previous_slash) {
        result.push_back(ch);
      }
      previous_slash = true;
    } else {
      result.push_back(ch);
      previous_slash = false;
    }
  }
  return result;
}

std::vector<std::string> split_path(std::string_view path) {
  const std::string normalized = trim_slashes(path);
  std::vector<std::string> parts;
  std::size_t begin = 0;
  while (begin <= normalized.size()) {
    const std::size_t end = normalized.find('/', begin);
    const std::size_t stop = end == std::string::npos ? normalized.size() : end;
    if (stop > begin) {
      parts.emplace_back(normalized.substr(begin, stop - begin));
    }
    if (end == std::string::npos) {
      break;
    }
    begin = end + 1;
  }
  return parts;
}

}  // namespace

const char* toString(PropagationType type) noexcept {
  switch (type) {
    case PropagationType::Private:
      return "private";
    case PropagationType::Shared:
      return "shared";
    case PropagationType::Slave:
      return "slave";
    case PropagationType::SharedAndSlave:
      return "shared+slave";
    case PropagationType::Unbindable:
      return "unbindable";
  }
  return "unknown";
}

std::string_view toStringView(PropagationType type) noexcept {
  return toString(type);
}

MountError::MountError(ErrorCode code, const std::string& message)
    : std::runtime_error(message), code_(code) {}

Mount::Mount(MountId id, MountNamespace* ns, Mount* parent,
             std::string mount_point, MountOptions options, EventId event_id)
    : id_(id),
      ns_(ns),
      parent_(parent),
      mount_point_(std::move(mount_point)),
      options_(std::move(options)),
      event_id_(event_id) {}

std::string Mount::path() const {
  if (parent_ == nullptr) {
    return "/";
  }
  std::string parent_path = parent_->path();
  if (parent_path.empty() || parent_path == "/") {
    return "/" + mount_point_;
  }
  return parent_path + "/" + mount_point_;
}

MountNamespace& Mount::mountNamespace() { return *ns_; }

const MountNamespace& Mount::mountNamespace() const { return *ns_; }

std::vector<Mount*> Mount::children() const {
  std::vector<Mount*> result;
  for (const auto& entry : mountpoints_) {
    result.insert(result.end(), entry.second.begin(), entry.second.end());
  }
  return result;
}

std::vector<Mount*> Mount::childrenAt(std::string_view mount_point) const {
  const std::string key =
      MountPropagationModel::normalizeMountPoint(mount_point);
  const auto it = mountpoints_.find(key);
  if (it == mountpoints_.end()) {
    return {};
  }
  return it->second;
}

Mount* Mount::topChildAt(std::string_view mount_point) const {
  const std::string key =
      MountPropagationModel::normalizeMountPoint(mount_point);
  const auto it = mountpoints_.find(key);
  if (it == mountpoints_.end() || it->second.empty()) {
    return nullptr;
  }
  return it->second.back();
}

bool Mount::hasChildren() const noexcept {
  for (const auto& entry : mountpoints_) {
    if (!entry.second.empty()) {
      return true;
    }
  }
  return false;
}

PropagationType Mount::propagationType() const noexcept {
  if (unbindable_) {
    return PropagationType::Unbindable;
  }
  if (is_shared_group(group_) && master_ != kNoPeerGroup) {
    return PropagationType::SharedAndSlave;
  }
  if (is_shared_group(group_)) {
    return PropagationType::Shared;
  }
  if (master_ != kNoPeerGroup) {
    return PropagationType::Slave;
  }
  return PropagationType::Private;
}

bool Mount::isPrivate() const noexcept {
  return propagationType() == PropagationType::Private;
}

bool Mount::isShared() const noexcept {
  return is_shared_group(group_);
}

bool Mount::isSlave() const noexcept { return master_ != kNoPeerGroup; }

bool Mount::isSharedAndSlave() const noexcept {
  return isShared() && isSlave();
}

bool Mount::isUnbindable() const noexcept { return unbindable_; }

std::optional<PeerGroupId> Mount::peerGroup() const noexcept {
  if (group_ == kNoPeerGroup) {
    return std::nullopt;
  }
  return group_;
}

std::optional<PeerGroupId> Mount::masterGroup() const noexcept {
  if (master_ == kNoPeerGroup) {
    return std::nullopt;
  }
  return master_;
}

Mount* Mount::master() noexcept {
  if (master_ == kNoPeerGroup || ns_ == nullptr || ns_->model_ == nullptr) {
    return nullptr;
  }
  return ns_->model_->groupRepresentative(master_);
}

const Mount* Mount::master() const noexcept {
  return const_cast<Mount*>(this)->master();
}

std::vector<Mount*> Mount::peerGroupMembers() const {
  if (group_ == kNoPeerGroup || ns_ == nullptr || ns_->model_ == nullptr) {
    return {};
  }
  return ns_->model_->peerGroupMembers(group_);
}

std::vector<Mount*> Mount::slaveMounts() const {
  if (group_ == kNoPeerGroup || ns_ == nullptr || ns_->model_ == nullptr) {
    return {};
  }
  return ns_->model_->slavesOf(group_);
}

MountNamespace::MountNamespace(NamespaceId id, std::string name,
                               bool privileged, MountPropagationModel* model)
    : id_(id),
      name_(std::move(name)),
      privileged_(privileged),
      model_(model) {}

Mount& MountNamespace::root() {
  if (root_ == nullptr) {
    throw MountError(ErrorCode::InternalInvariant,
                     "mount namespace has no root mount");
  }
  return *root_;
}

const Mount& MountNamespace::root() const {
  if (root_ == nullptr) {
    throw MountError(ErrorCode::InternalInvariant,
                     "mount namespace has no root mount");
  }
  return *root_;
}

Mount* MountNamespace::findMount(MountId id) const {
  const auto it = mounts_.find(id);
  return it == mounts_.end() ? nullptr : it->second;
}

Mount* MountNamespace::findByPath(std::string_view path) const {
  if (root_ == nullptr) {
    return nullptr;
  }
  const std::string relative = trim_slashes(path);
  const std::string target =
      relative.empty() ? std::string("/") : "/" + relative;
  if (target == "/") {
    return root_;
  }

  Mount* result = nullptr;
  std::function<void(Mount&)> visit = [&](Mount& node) {
    for (const auto& entry : node.mountpoints_) {
      if (entry.second.empty()) {
        continue;
      }
      Mount* child = entry.second.back();
      if (!child->alive_) {
        continue;
      }
      if (child->path() == target) {
        result = child;
      }
      visit(*child);
    }
  };
  visit(*root_);
  return result;
}

bool MountNamespace::contains(const Mount* mount) const noexcept {
  if (mount == nullptr) {
    return false;
  }
  const auto it = mounts_.find(mount->id());
  return it != mounts_.end() && it->second == mount;
}

std::vector<Mount*> MountNamespace::mounts() const {
  std::vector<Mount*> result;
  result.reserve(mounts_.size());
  for (const auto& entry : mounts_) {
    result.push_back(entry.second);
  }
  return result;
}

std::string MountNamespace::dump() const {
  std::ostringstream out;
  for (const auto& entry : mounts_) {
    const Mount& mount = *entry.second;
    const MountId parent_id =
        mount.parent_ == nullptr ? kNoMount : mount.parent_->id();
    out << mount.id() << ' ' << parent_id << ' ' << mount.path();
    switch (mount.propagationType()) {
      case PropagationType::Private:
        out << " private";
        break;
      case PropagationType::Shared:
        out << " shared:" << mount.group_;
        break;
      case PropagationType::Slave:
        out << " master:" << mount.master_;
        break;
      case PropagationType::SharedAndSlave:
        out << " shared:" << mount.group_ << " master:" << mount.master_;
        break;
      case PropagationType::Unbindable:
        out << " unbindable";
        break;
    }
    out << " - " << mount.source() << ' ' << mount.fsType();
    if (mount.readOnly()) {
      out << " ro";
    } else {
      out << " rw";
    }
    out << '\n';
  }
  return out.str();
}

MountPropagationModel::MountPropagationModel() = default;
MountPropagationModel::~MountPropagationModel() = default;

MountPropagationModel::MountPropagationModel(
    MountPropagationModel&& other) noexcept
    : mounts_(std::move(other.mounts_)),
      tombstones_(std::move(other.tombstones_)),
      namespaces_(std::move(other.namespaces_)),
      groups_(std::move(other.groups_)),
      next_mount_id_(other.next_mount_id_),
      next_namespace_id_(other.next_namespace_id_),
      next_group_id_(other.next_group_id_),
      next_event_id_(other.next_event_id_),
      next_auto_namespace_(other.next_auto_namespace_) {
  for (auto& entry : namespaces_) {
    entry.second->model_ = this;
  }
}

MountPropagationModel& MountPropagationModel::operator=(
    MountPropagationModel&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  mounts_ = std::move(other.mounts_);
  tombstones_ = std::move(other.tombstones_);
  namespaces_ = std::move(other.namespaces_);
  groups_ = std::move(other.groups_);
  next_mount_id_ = other.next_mount_id_;
  next_namespace_id_ = other.next_namespace_id_;
  next_group_id_ = other.next_group_id_;
  next_event_id_ = other.next_event_id_;
  next_auto_namespace_ = other.next_auto_namespace_;
  for (auto& entry : namespaces_) {
    entry.second->model_ = this;
  }
  return *this;
}

std::string MountPropagationModel::normalizeMountPoint(
    std::string_view path) {
  std::string result = trim_slashes(path);
  if (result.empty()) {
    throw MountError(ErrorCode::InvalidArgument,
                     "mount point must not be empty or the root directory");
  }

  const auto parts = split_path(result);
  if (parts.empty()) {
    throw MountError(ErrorCode::InvalidArgument, "invalid mount point");
  }
  for (const auto& part : parts) {
    if (part == "." || part == "..") {
      throw MountError(ErrorCode::InvalidArgument,
                       "relative path components are not valid mount points");
    }
  }
  return result;
}

MountNamespace& MountPropagationModel::createNamespaceImpl(
    std::string name, const MountOptions& root_options, bool privileged) {
  const NamespaceId ns_id = next_namespace_id_++;
  auto ns = std::unique_ptr<MountNamespace>(
      new MountNamespace(ns_id, name, privileged, this));
  MountNamespace* ns_ptr = ns.get();
  namespaces_.emplace(ns_id, std::move(ns));
  makeRootMount(*ns_ptr, root_options);
  return *ns_ptr;
}

MountNamespace& MountPropagationModel::createNamespace(std::string name) {
  if (name.empty()) {
    name = "namespace-" + std::to_string(next_auto_namespace_++);
  }
  MountOptions root;
  root.source = name + ":root";
  root.fs_type = "rootfs";
  return createNamespaceImpl(std::move(name), root, true);
}

MountNamespace& MountPropagationModel::createNamespace(
    std::string name, const MountOptions& root_options) {
  if (name.empty()) {
    name = "namespace-" + std::to_string(next_auto_namespace_++);
  }
  return createNamespaceImpl(std::move(name), root_options, true);
}

Mount& MountPropagationModel::makeRootMount(MountNamespace& ns,
                                            const MountOptions& options) {
  const MountId mount_id = next_mount_id_++;
  auto mount = std::unique_ptr<Mount>(
      new Mount(mount_id, &ns, nullptr, "/", options, 0));
  Mount* raw = mount.get();
  mounts_.emplace(mount_id, std::move(mount));
  ns.root_ = raw;
  ns.mounts_.emplace(mount_id, raw);
  return *raw;
}

MountNamespace* MountPropagationModel::findNamespace(NamespaceId id) const {
  const auto it = namespaces_.find(id);
  return it == namespaces_.end() ? nullptr : it->second.get();
}

std::vector<MountNamespace*> MountPropagationModel::namespaces() const {
  std::vector<MountNamespace*> result;
  result.reserve(namespaces_.size());
  for (const auto& entry : namespaces_) {
    result.push_back(entry.second.get());
  }
  return result;
}

std::size_t MountPropagationModel::namespaceCount() const noexcept {
  return namespaces_.size();
}

bool MountPropagationModel::removeNamespace(NamespaceId id) {
  const auto it = namespaces_.find(id);
  if (it == namespaces_.end()) {
    return false;
  }

  MountNamespace* ns = it->second.get();
  std::vector<Mount*> owned = ns->mounts();
  for (Mount* mount : owned) {
    leaveGroup(*mount);
  }
  for (Mount* mount : owned) {
    mount->alive_ = false;
    mount->ns_ = nullptr;
    mount->parent_ = nullptr;
    mount->mountpoints_.clear();
    const auto mount_it = mounts_.find(mount->id());
    if (mount_it != mounts_.end()) {
      tombstones_.push_back(std::move(mount_it->second));
      mounts_.erase(mount_it);
    }
  }
  namespaces_.erase(it);
  return true;
}

MountPropagationModel::PeerGroup& MountPropagationModel::ensureGroup(
    PeerGroupId group, PeerGroupId master) {
  if (group == kNoPeerGroup) {
    throw MountError(ErrorCode::InternalInvariant,
                     "attempted to use an empty peer group id");
  }
  PeerGroup& peer_group = groups_[group];
  peer_group.id = group;
  if (peer_group.master == kNoPeerGroup) {
    peer_group.master = master;
  } else if (master != kNoPeerGroup && peer_group.master != master) {
    throw MountError(ErrorCode::PropagationCycle,
                     "peer group is already slaved to a different master");
  }
  return peer_group;
}

PeerGroupId MountPropagationModel::allocateGroup(PeerGroupId master) {
  const PeerGroupId group = next_group_id_++;
  PeerGroup& peer_group = groups_[group];
  peer_group.id = group;
  peer_group.master = master;
  return group;
}

void MountPropagationModel::joinGroup(Mount& mount, PeerGroupId group,
                                      PeerGroupId master) {
  if (group == kNoPeerGroup) {
    mount.group_ = kNoPeerGroup;
    return;
  }
  if (mount.unbindable_) {
    throw MountError(ErrorCode::InternalInvariant,
                     "an unbindable mount cannot join a peer group");
  }
  ensureGroup(group, master);
  mount.group_ = group;
  mount.master_ = master;
  groups_[group].members.insert(&mount);
}

void MountPropagationModel::leaveGroup(Mount& mount) {
  if (mount.group_ != kNoPeerGroup) {
    const PeerGroupId group = mount.group_;
    const auto it = groups_.find(mount.group_);
    if (it != groups_.end()) {
      it->second.members.erase(&mount);
    }
    if (it != groups_.end()) {
      pruneEmptyGroup(group);
    }
  }
  mount.group_ = kNoPeerGroup;
  mount.master_ = kNoPeerGroup;
}

void MountPropagationModel::pruneEmptyGroup(PeerGroupId group) {
  if (group == kNoPeerGroup) {
    return;
  }
  const auto it = groups_.find(group);
  if (it == groups_.end() || !it->second.members.empty()) {
    return;
  }

  const PeerGroupId fallback_master = it->second.master;
  for (const auto& entry : mounts_) {
    Mount* mount = entry.second.get();
    if (mount->master_ == group) {
      mount->master_ = fallback_master;
    }
  }
  for (auto& entry : groups_) {
    if (entry.second.master == group) {
      entry.second.master = fallback_master;
    }
  }
  groups_.erase(group);
}

void MountPropagationModel::setMountState(Mount& mount, ChildState state) {
  leaveGroup(mount);
  mount.unbindable_ = state.unbindable;
  if (state.unbindable) {
    if (state.group != kNoPeerGroup || state.master != kNoPeerGroup) {
      throw MountError(ErrorCode::InternalInvariant,
                       "unbindable mount cannot be shared or slave");
    }
    return;
  }
  mount.master_ = state.master;
  if (state.group != kNoPeerGroup) {
    joinGroup(mount, state.group, state.master);
  }
}

Mount& MountPropagationModel::createMountRaw(Mount& parent,
                                             std::string mount_point,
                                             const MountOptions& options,
                                             EventId event_id,
                                             ChildState state) {
  if (!parent.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved,
                     "cannot attach a mount below a removed mount");
  }
  const std::string key = normalizeMountPoint(mount_point);

  const MountId mount_id = next_mount_id_++;
  auto mount = std::unique_ptr<Mount>(
      new Mount(mount_id, parent.ns_, &parent, key, options, event_id));
  Mount* raw = mount.get();
  mounts_.emplace(mount_id, std::move(mount));
  parent.ns_->mounts_.emplace(mount_id, raw);
  parent.mountpoints_[key].push_back(raw);
  setMountState(*raw, state);
  return *raw;
}

Mount* MountPropagationModel::groupRepresentative(PeerGroupId group) const {
  const auto it = groups_.find(group);
  if (it == groups_.end() || it->second.members.empty()) {
    return nullptr;
  }
  return *it->second.members.begin();
}

std::vector<Mount*> MountPropagationModel::mastersOf(
    PeerGroupId master) const {
  std::vector<Mount*> result;
  if (master == kNoPeerGroup) {
    return result;
  }
  for (const auto& entry : mounts_) {
    Mount* mount = entry.second.get();
    if (mount->alive_ && mount->master_ == master) {
      result.push_back(mount);
    }
  }
  return result;
}

std::vector<Mount*> MountPropagationModel::groupMembers(
    PeerGroupId group) const {
  std::vector<Mount*> result;
  const auto it = groups_.find(group);
  if (it == groups_.end()) {
    return result;
  }
  result.assign(it->second.members.begin(), it->second.members.end());
  return result;
}

bool MountPropagationModel::groupCycle(PeerGroupId group,
                                       std::set<PeerGroupId>& visiting,
                                       std::set<PeerGroupId>& done) const {
  if (group == kNoPeerGroup) {
    return false;
  }
  if (done.count(group) != 0) {
    return false;
  }
  if (visiting.count(group) != 0) {
    return true;
  }
  const auto it = groups_.find(group);
  if (it == groups_.end()) {
    return false;
  }
  visiting.insert(group);
  if (groupCycle(it->second.master, visiting, done)) {
    return true;
  }
  visiting.erase(group);
  done.insert(group);
  return false;
}

Mount* MountPropagationModel::findMount(MountId id) const {
  const auto it = mounts_.find(id);
  return it == mounts_.end() ? nullptr : it->second.get();
}

Mount* MountPropagationModel::findByPath(const MountNamespace& ns,
                                         std::string_view path) const {
  return ns.findByPath(path);
}

std::vector<Mount*> MountPropagationModel::allMounts() const {
  std::vector<Mount*> result;
  result.reserve(mounts_.size());
  for (const auto& entry : mounts_) {
    result.push_back(entry.second.get());
  }
  return result;
}

std::vector<Mount*> MountPropagationModel::peerGroupMembers(
    PeerGroupId group) const {
  return groupMembers(group);
}

std::vector<Mount*> MountPropagationModel::slavesOf(
    PeerGroupId group) const {
  return mastersOf(group);
}

bool MountPropagationModel::hasPropagationCycle() const {
  std::set<PeerGroupId> done;
  for (const auto& entry : groups_) {
    std::set<PeerGroupId> visiting;
    if (groupCycle(entry.first, visiting, done)) {
      return true;
    }
  }
  return false;
}

std::vector<MountPropagationModel::DestinationLevel>
MountPropagationModel::destinationLevels(
    Mount& destination_parent, const ChildState& first_level_state) {
  std::vector<DestinationLevel> levels;

  DestinationLevel first;
  first.state = first_level_state;
  if (destination_parent.group_ != kNoPeerGroup) {
    first.parents = groupMembers(destination_parent.group_);
  } else {
    first.parents.push_back(&destination_parent);
  }
  levels.push_back(std::move(first));

  if (destination_parent.group_ == kNoPeerGroup) {
    return levels;
  }

  std::set<PeerGroupId> path;
  std::set<PeerGroupId> seen;
  path.insert(destination_parent.group_);
  seen.insert(destination_parent.group_);

  std::function<void(PeerGroupId, PeerGroupId)> visit_slaves =
      [&](PeerGroupId master_group, PeerGroupId upstream_child_group) {
        for (Mount* slave : mastersOf(master_group)) {
          if (slave == nullptr || !slave->alive_) {
            continue;
          }
          if (slave->group_ != kNoPeerGroup) {
            const PeerGroupId slave_group = slave->group_;
            if (path.count(slave_group) != 0) {
              throw MountError(ErrorCode::PropagationCycle,
                               "mount propagation encountered a peer-group cycle");
            }
            if (seen.count(slave_group) != 0) {
              continue;
            }
            seen.insert(slave_group);
            path.insert(slave_group);

            DestinationLevel level;
            level.state.group = allocateGroup(upstream_child_group);
            level.state.master = upstream_child_group;
            level.parents = groupMembers(slave_group);
            const PeerGroupId child_group = level.state.group;
            levels.push_back(std::move(level));

            visit_slaves(slave_group, child_group);
            path.erase(slave_group);
            continue;
          }

          DestinationLevel level;
          level.state.group = kNoPeerGroup;
          level.state.master = upstream_child_group;
          level.parents.push_back(slave);
          levels.push_back(std::move(level));
        }
      };

  visit_slaves(destination_parent.group_,
               first_level_state.group == kNoPeerGroup
                   ? first_level_state.master
                   : first_level_state.group);
  return levels;
}

std::vector<MountPropagationModel::PlannedNode>
MountPropagationModel::planSingleMount(
    Mount& destination_parent, const std::string& mount_point,
    const MountOptions& options, const Mount& source, bool is_bind,
    bool recursive_bind) {
  const std::string key = normalizeMountPoint(mount_point);
  const bool destination_shared =
      destination_parent.group_ != kNoPeerGroup;

  ChildState first_state;
  if (is_bind) {
    if (source.unbindable_) {
      throw MountError(ErrorCode::UnbindableSource,
                       "an unbindable mount cannot be used as a bind source");
    }
    if (source.group_ != kNoPeerGroup) {
      first_state.group = source.group_;
      first_state.master = source.master_;
    } else {
      first_state.master = source.master_;
      if (destination_shared) {
        first_state.group = allocateGroup(first_state.master);
      }
    }
  } else if (destination_shared) {
    first_state.group = allocateGroup();
  }

  const EventId root_event = next_event_id_++;
  const std::vector<DestinationLevel> levels =
      destinationLevels(destination_parent, first_state);

  std::map<const Mount*, EventId> event_ids;
  if (recursive_bind) {
    std::function<void(const Mount&)> assign_event_ids =
        [&](const Mount& node) {
          event_ids.emplace(&node, next_event_id_++);
          for (const auto& entry : node.mountpoints_) {
            for (Mount* child : entry.second) {
              if (child->alive_ && !child->unbindable_) {
                assign_event_ids(*child);
              }
            }
          }
        };
    event_ids.emplace(&source, root_event);
    for (const auto& entry : source.mountpoints_) {
      for (Mount* child : entry.second) {
        if (child->alive_ && !child->unbindable_) {
          assign_event_ids(*child);
        }
      }
    }
  }

  struct LevelState {
    std::map<const Mount*, ChildState> states;
  };
  std::vector<LevelState> level_states(levels.size());

  if (recursive_bind) {
    for (std::size_t index = 0; index < levels.size(); ++index) {
      std::function<void(const Mount&, const ChildState&)> visit =
          [&](const Mount& node, const ChildState& state) {
            level_states[index].states.emplace(&node, state);
            for (const auto& entry : node.mountpoints_) {
              for (Mount* child : entry.second) {
                if (!child->alive_ || child->unbindable_) {
                  continue;
                }

                ChildState child_state;
                if (child->group_ != kNoPeerGroup) {
                  child_state.group = child->group_;
                  child_state.master = child->master_;
                } else {
                  if (state.group != kNoPeerGroup) {
                    PeerGroupId master = child->master_;
                    if (index > 0) {
                      const auto previous =
                          level_states[index - 1].states.find(child);
                      if (previous != level_states[index - 1].states.end()) {
                        master = previous->second.group != kNoPeerGroup
                                     ? previous->second.group
                                     : previous->second.master;
                      }
                    }
                    child_state.group = allocateGroup(master);
                    child_state.master = master;
                  } else {
                    child_state.group = kNoPeerGroup;
                    child_state.master = child->master_;
                    if (index > 0) {
                      const auto previous =
                          level_states[index - 1].states.find(child);
                      if (previous != level_states[index - 1].states.end()) {
                        child_state.master =
                            previous->second.group != kNoPeerGroup
                                ? previous->second.group
                                : previous->second.master;
                      }
                    }
                  }
                }
                visit(*child, child_state);
              }
            }
          };
      visit(source, levels[index].state);
    }
  }

  std::vector<PlannedNode> roots;
  for (std::size_t level_index = 0; level_index < levels.size();
       ++level_index) {
    const auto& level = levels[level_index];
    for (Mount* parent : level.parents) {
      if (parent == nullptr || !parent->alive_) {
        continue;
      }
      PlannedNode root;
      root.parent = parent;
      root.mount_point = key;
      root.options = options;
      root.event_id = root_event;
      root.state = level.state;

      if (recursive_bind) {
        std::function<void(PlannedNode&, const Mount&)> populate =
            [&](PlannedNode& planned_parent, const Mount& source_parent) {
              for (const auto& entry : source_parent.mountpoints_) {
                for (Mount* source_child : entry.second) {
                  if (!source_child->alive_ || source_child->unbindable_) {
                    continue;
                  }
                  const auto event_it = event_ids.find(source_child);
                  const auto state_it =
                      level_states[level_index].states.find(source_child);
                  if (event_it == event_ids.end() ||
                      state_it == level_states[level_index].states.end()) {
                    continue;
                  }
                  PlannedNode child;
                  child.mount_point = source_child->mount_point_;
                  child.options = source_child->options_;
                  child.event_id = event_it->second;
                  child.state = state_it->second;
                  populate(child, *source_child);
                  planned_parent.children.push_back(std::move(child));
                }
              }
            };
        populate(root, source);
      }
      roots.push_back(std::move(root));
    }
  }
  return roots;
}

void MountPropagationModel::executePlannedNodes(
    std::vector<PlannedNode>& nodes) {
  std::function<void(PlannedNode&)> execute = [&](PlannedNode& node) {
    Mount& created = createMountRaw(*node.parent, node.mount_point, node.options,
                                    node.event_id, node.state);
    for (PlannedNode& child : node.children) {
      child.parent = &created;
      execute(child);
    }
  };
  for (PlannedNode& node : nodes) {
    execute(node);
  }
}

Mount& MountPropagationModel::mount(Mount& parent, std::string mount_point,
                                    std::string source, std::string fs_type,
                                    bool read_only) {
  MountOptions options;
  options.source = std::move(source);
  options.fs_type = std::move(fs_type);
  options.read_only = read_only;
  return mount(parent, std::move(mount_point), options);
}

Mount& MountPropagationModel::mount(Mount& parent, std::string mount_point,
                                    const MountOptions& options) {
  if (!parent.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved,
                     "cannot mount below a removed mount");
  }

  MountOptions event_options = options;
  Mount content_source = Mount(kNoMount, parent.ns_, nullptr, "/", event_options,
                               0);
  std::vector<PlannedNode> plans =
      planSingleMount(parent, mount_point, event_options, content_source, false,
                      false);
  if (plans.empty()) {
    throw MountError(ErrorCode::InternalInvariant,
                     "mount event produced no destination");
  }
  const std::string key = normalizeMountPoint(mount_point);
  Mount* prop_root = nullptr;
  executePlannedNodes(plans);

  for (const PlannedNode& plan : plans) {
    if (plan.parent == &parent) {
      for (Mount* child : parent.mountpoints_[key]) {
        if (child->eventId() == plan.event_id &&
            child->mountPoint() == key) {
          prop_root = child;
        }
      }
    }
  }
  if (prop_root == nullptr) {
    throw MountError(ErrorCode::InternalInvariant,
                     "unable to identify the originating mount");
  }
  return *prop_root;
}

Mount& MountPropagationModel::mountChild(Mount& parent,
                                         std::string mount_point,
                                         std::string source,
                                         std::string fs_type,
                                         bool read_only) {
  return mount(parent, std::move(mount_point), std::move(source),
               std::move(fs_type), read_only);
}

Mount& MountPropagationModel::addMount(Mount& parent, std::string mount_point,
                                       std::string source, std::string fs_type,
                                       bool read_only) {
  return mount(parent, std::move(mount_point), std::move(source),
               std::move(fs_type), read_only);
}

Mount& MountPropagationModel::submount(Mount& parent, std::string mount_point,
                                       std::string source, std::string fs_type,
                                       bool read_only) {
  return mount(parent, std::move(mount_point), std::move(source),
               std::move(fs_type), read_only);
}

Mount& MountPropagationModel::bindMount(Mount& source,
                                        Mount& destination_parent,
                                        std::string mount_point,
                                        bool recursive) {
  if (!source.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved,
                     "cannot bind from a removed mount");
  }
  if (!destination_parent.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved,
                     "cannot bind below a removed mount");
  }
  if (source.unbindable_) {
    throw MountError(ErrorCode::UnbindableSource,
                     "an unbindable mount cannot be used as a bind source");
  }

  const std::string key = normalizeMountPoint(mount_point);
  std::vector<PlannedNode> plans = planSingleMount(
      destination_parent, key, source.options_, source, true, recursive);
  if (plans.empty()) {
    throw MountError(ErrorCode::InternalInvariant,
                     "bind event produced no destination");
  }
  executePlannedNodes(plans);

  Mount* created = destination_parent.topChildAt(key);
  if (created == nullptr) {
    throw MountError(ErrorCode::InternalInvariant,
                     "bind event did not create a mount");
  }
  return *created;
}

Mount& MountPropagationModel::bindMount(Mount& source, Mount& destination) {
  return bindMountTo(source, destination, false);
}

Mount& MountPropagationModel::bindMountTo(Mount& source, Mount& destination,
                                          bool recursive) {
  if (destination.parent_ == nullptr) {
    throw MountError(ErrorCode::InvalidArgument,
                     "a root mount cannot be used as a bind destination");
  }
  return bindMount(source, *destination.parent_, destination.mount_point_,
                   recursive);
}

void MountPropagationModel::applyPropagation(Mount& mount,
                                             PropagationType type) {
  if (!mount.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved, "mount has already been removed");
  }
  switch (type) {
    case PropagationType::Shared: {
      if (mount.group_ != kNoPeerGroup) {
        return;
      }
      const PeerGroupId previous_master = mount.master_;
      mount.unbindable_ = false;
      const PeerGroupId group = allocateGroup(previous_master);
      joinGroup(mount, group, previous_master);
      return;
    }
    case PropagationType::Slave: {
      if (mount.group_ == kNoPeerGroup) {
        return;
      }
      const PeerGroupId former_group = mount.group_;
      const PeerGroupId previous_master = mount.master_;
      leaveGroup(mount);
      const auto group_it = groups_.find(former_group);
      if (group_it != groups_.end() && !group_it->second.members.empty()) {
        mount.master_ = former_group;
      } else if (previous_master != kNoPeerGroup) {
        mount.master_ = previous_master;
      }
      return;
    }
    case PropagationType::Private:
      leaveGroup(mount);
      mount.unbindable_ = false;
      return;
    case PropagationType::Unbindable:
      leaveGroup(mount);
      mount.unbindable_ = true;
      return;
    case PropagationType::SharedAndSlave:
      if (mount.group_ != kNoPeerGroup) {
        return;
      }
      if (mount.master_ == kNoPeerGroup) {
        throw MountError(
            ErrorCode::InvalidArgument,
            "a mount must be a slave before it can be shared-and-slave");
      }
      joinGroup(mount, allocateGroup(mount.master_), mount.master_);
      return;
  }
}

void MountPropagationModel::applyPropagationRecursive(Mount& mount,
                                                      PropagationType type,
                                                      bool recursive) {
  std::vector<Mount*> subtree;
  std::function<void(Mount&)> collect = [&](Mount& node) {
    subtree.push_back(&node);
    for (const auto& entry : node.mountpoints_) {
      for (Mount* child : entry.second) {
        if (child->alive_) {
          collect(*child);
        }
      }
    }
  };
  collect(mount);
  for (Mount* node : subtree) {
    applyPropagation(*node, type);
    if (!recursive) {
      break;
    }
  }
}

void MountPropagationModel::makeShared(Mount& mount, bool recursive) {
  applyPropagationRecursive(mount, PropagationType::Shared, recursive);
}

void MountPropagationModel::makeSlave(Mount& mount, bool recursive) {
  if (!recursive) {
    applyPropagation(mount, PropagationType::Slave);
    return;
  }

  std::set<Mount*> subtree;
  std::function<void(Mount&)> collect = [&](Mount& node) {
    subtree.insert(&node);
    for (const auto& entry : node.mountpoints_) {
      for (Mount* child : entry.second) {
        if (child->alive_) {
          collect(*child);
        }
      }
    }
  };
  collect(mount);

  std::set<PeerGroupId> touched_groups;
  for (Mount* node : subtree) {
    if (node->group_ != kNoPeerGroup) {
      touched_groups.insert(node->group_);
    }
  }

  for (const PeerGroupId group_id : touched_groups) {
    const auto group_it = groups_.find(group_id);
    if (group_it == groups_.end()) {
      continue;
    }
    std::vector<Mount*> inside;
    std::vector<Mount*> outside;
    for (Mount* member : group_it->second.members) {
      if (member != nullptr && member->alive_) {
        (subtree.count(member) != 0 ? inside : outside).push_back(member);
      }
    }
    if (inside.empty()) {
      continue;
    }

    const PeerGroupId previous_master = group_it->second.master;
    for (Mount* member : inside) {
      leaveGroup(*member);
      member->master_ = outside.empty() ? previous_master : group_id;
    }
  }
}

void MountPropagationModel::makePrivate(Mount& mount, bool recursive) {
  applyPropagationRecursive(mount, PropagationType::Private, recursive);
}

void MountPropagationModel::makeUnbindable(Mount& mount, bool recursive) {
  applyPropagationRecursive(mount, PropagationType::Unbindable, recursive);
}

void MountPropagationModel::setPropagation(Mount& mount,
                                           PropagationType type,
                                           bool recursive) {
  applyPropagationRecursive(mount, type, recursive);
}

std::vector<Mount*> MountPropagationModel::collectUnmountTargets(
    Mount& target, bool require_topmost) const {
  if (!target.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved, "mount has already been removed");
  }
  if (target.parent_ == nullptr) {
    throw MountError(ErrorCode::InvalidArgument,
                     "the root mount cannot be unmounted");
  }
  Mount& parent = *target.parent_;
  const std::string& key = target.mount_point_;
  if (require_topmost) {
    const auto it = parent.mountpoints_.find(key);
    if (it == parent.mountpoints_.end() || it->second.empty() ||
        it->second.back() != &target) {
      throw MountError(ErrorCode::NotTopmost,
                       "only the topmost mount at a mount point can be unmounted");
    }
  }

  std::vector<Mount*> result;
  result.push_back(&parent);
  if (parent.group_ == kNoPeerGroup) {
    return result;
  }

  for (Mount* peer : groupMembers(parent.group_)) {
    if (peer != &parent) {
      result.push_back(peer);
    }
  }

  std::set<PeerGroupId> path;
  std::set<PeerGroupId> seen;
  path.insert(parent.group_);
  seen.insert(parent.group_);

  std::function<void(PeerGroupId)> visit = [&](PeerGroupId master_group) {
    for (Mount* slave : mastersOf(master_group)) {
      if (!slave->alive_) {
        continue;
      }
      if (slave->group_ != kNoPeerGroup) {
        const PeerGroupId group = slave->group_;
        if (path.count(group) != 0) {
          throw MountError(
              ErrorCode::PropagationCycle,
              "unmount propagation encountered a peer-group cycle");
        }
        if (seen.count(group) != 0) {
          continue;
        }
        seen.insert(group);
        path.insert(group);
        for (Mount* member : groupMembers(group)) {
          result.push_back(member);
        }
        visit(group);
        path.erase(group);
      } else {
        result.push_back(slave);
      }
    }
  };
  visit(parent.group_);
  return result;
}

void MountPropagationModel::removeMountNode(
    Mount& mount, std::vector<MountId>& removed) {
  if (!mount.alive_) {
    return;
  }

  if (mount.parent_ != nullptr) {
    auto& stack = mount.parent_->mountpoints_[mount.mount_point_];
    stack.erase(std::remove(stack.begin(), stack.end(), &mount), stack.end());
    if (stack.empty()) {
      mount.parent_->mountpoints_.erase(mount.mount_point_);
    }
  }

  leaveGroup(mount);
  mount.ns_->mounts_.erase(mount.id_);
  const MountId id = mount.id_;
  mount.alive_ = false;
  mount.ns_ = nullptr;
  mount.parent_ = nullptr;
  mount.mountpoints_.clear();
  const auto it = mounts_.find(id);
  if (it != mounts_.end()) {
    tombstones_.push_back(std::move(it->second));
    mounts_.erase(it);
  }
  removed.push_back(id);
}

void MountPropagationModel::removeMountTree(Mount& mount,
                                            std::vector<MountId>& removed) {
  if (!mount.alive_) {
    return;
  }
  std::vector<Mount*> children;
  for (const auto& entry : mount.mountpoints_) {
    children.insert(children.end(), entry.second.begin(), entry.second.end());
  }
  for (Mount* child : children) {
    removeMountTree(*child, removed);
  }
  removeMountNode(mount, removed);
}

std::vector<MountId> MountPropagationModel::unmount(Mount& target,
                                                    bool recursive) {
  if (!target.alive_) {
    throw MountError(ErrorCode::AlreadyRemoved, "mount has already been removed");
  }
  if (!recursive && target.hasChildren()) {
    throw MountError(ErrorCode::Busy,
                     "mount has submounts; use a recursive unmount");
  }

  const std::vector<Mount*> destination_parents =
      collectUnmountTargets(target, true);

  std::vector<MountId> candidate_ids;
  for (Mount* parent : destination_parents) {
    if (parent == nullptr || !parent->alive_) {
      continue;
    }
    const auto it = parent->mountpoints_.find(target.mount_point_);
    if (it == parent->mountpoints_.end() || it->second.empty()) {
      continue;
    }
    Mount* candidate = it->second.back();
    if (!recursive && candidate->hasChildren()) {
      throw MountError(ErrorCode::Busy,
                       "a propagated mount has submounts; use a recursive unmount");
    }
    candidate_ids.push_back(candidate->id());
  }

  std::vector<MountId> removed;
  for (const MountId id : candidate_ids) {
    Mount* still_present = findMount(id);
    if (still_present == nullptr || !still_present->alive_) {
      continue;
    }
    removeMountTree(*still_present, removed);
  }
  return removed;
}

std::vector<MountId> MountPropagationModel::unmount(MountNamespace& ns,
                                                    std::string_view path,
                                                    bool recursive) {
  Mount* target = ns.findByPath(path);
  if (target == nullptr) {
    throw MountError(ErrorCode::MountNotFound,
                     "no mount exists at the requested path");
  }
  return unmount(*target, recursive);
}

void MountPropagationModel::collectUnbindableCloneRejections(
    const Mount& mount, std::vector<MountId>& ids) const {
  if (mount.unbindable_) {
    ids.push_back(mount.id_);
  }
  for (const auto& entry : mount.mountpoints_) {
    for (Mount* child : entry.second) {
      if (child->alive_) {
        collectUnbindableCloneRejections(*child, ids);
      }
    }
  }
}

MountNamespace& MountPropagationModel::cloneNamespace(
    const MountNamespace& source, const CloneOptions& options) {
  CloneMode mode = options.mode;
  const bool reject_unbindable =
      options.reject_unbindable || mode == CloneMode::RejectUnbindable;
  if (mode == CloneMode::RejectUnbindable) {
    mode = CloneMode::PreservePeerGroups;
  }

  if (reject_unbindable) {
    std::vector<MountId> unbindable;
    collectUnbindableCloneRejections(source.root(), unbindable);
    if (!unbindable.empty()) {
      throw MountError(ErrorCode::CloneRejected,
                       "mount namespace contains an unbindable subtree");
    }
  }

  std::string name = options.name;
  if (name.empty()) {
    name = source.name() + "-clone-" +
           std::to_string(next_auto_namespace_++);
  }
  const NamespaceId ns_id = next_namespace_id_++;
  const bool clone_privileged =
      source.privileged() && mode != CloneMode::MakeSlave;
  auto ns_owner = std::unique_ptr<MountNamespace>(new MountNamespace(
      ns_id, name, clone_privileged, this));
  MountNamespace* ns = ns_owner.get();
  namespaces_.emplace(ns_id, std::move(ns_owner));

  std::map<const Mount*, Mount*> mapping;
  std::function<Mount*(const Mount&, Mount*)> copy_tree =
      [&](const Mount& original, Mount* parent) {
        const MountId mount_id = next_mount_id_++;
        auto mount = std::unique_ptr<Mount>(new Mount(
            mount_id, ns, parent, original.mount_point_, original.options_,
            original.event_id_));
        Mount* copy = mount.get();
        mounts_.emplace(mount_id, std::move(mount));
        ns->mounts_.emplace(mount_id, copy);
        mapping.emplace(&original, copy);
        if (parent == nullptr) {
          ns->root_ = copy;
        } else {
          parent->mountpoints_[copy->mount_point_].push_back(copy);
        }

        for (const auto& entry : original.mountpoints_) {
          for (Mount* child : entry.second) {
            if (child->alive_) {
              copy_tree(*child, copy);
            }
          }
        }
        return copy;
      };

  copy_tree(source.root(), nullptr);

  for (const auto& entry : mapping) {
    const Mount& original = *entry.first;
    Mount* copy = entry.second;
    ChildState state;
    state.unbindable = original.unbindable_;
    switch (mode) {
      case CloneMode::PreservePeerGroups:
      case CloneMode::RejectUnbindable:
        state.group = original.group_;
        state.master = original.master_;
        break;
      case CloneMode::MakeSlave:
        state.group = kNoPeerGroup;
        state.master = original.group_ != kNoPeerGroup ? original.group_
                                                       : original.master_;
        break;
      case CloneMode::MakePrivate:
        state.group = kNoPeerGroup;
        state.master = kNoPeerGroup;
        state.unbindable = false;
        break;
    }
    setMountState(*copy, state);
  }

  return *ns;
}

MountNamespace& MountPropagationModel::cloneNamespace(
    const MountNamespace& source, CloneMode mode) {
  CloneOptions options;
  options.mode = mode;
  return cloneNamespace(source, options);
}

MountNamespace& MountPropagationModel::cloneNamespaceAsSlave(
    const MountNamespace& source, std::string name) {
  CloneOptions options;
  options.mode = CloneMode::MakeSlave;
  options.name = std::move(name);
  return cloneNamespace(source, options);
}

MountNamespace& MountPropagationModel::cloneNamespacePrivate(
    const MountNamespace& source, std::string name) {
  CloneOptions options;
  options.mode = CloneMode::MakePrivate;
  options.name = std::move(name);
  return cloneNamespace(source, options);
}

MountNamespace& MountPropagationModel::cloneNamespaceRejectingUnbindable(
    const MountNamespace& source, std::string name) {
  CloneOptions options;
  options.mode = CloneMode::RejectUnbindable;
  options.name = std::move(name);
  return cloneNamespace(source, options);
}

std::vector<std::string> MountPropagationModel::validationErrors() const {
  std::vector<std::string> errors;
  std::set<const Mount*> visited;

  for (const auto& ns_entry : namespaces_) {
    const MountNamespace& ns = *ns_entry.second;
    if (ns.root_ == nullptr) {
      errors.push_back("namespace " + std::to_string(ns.id_) +
                       " has no root mount");
      continue;
    }
    if (ns.root_->parent_ != nullptr) {
      errors.push_back("namespace " + std::to_string(ns.id_) +
                       " root has a parent");
    }
    if (ns.mounts_.empty()) {
      errors.push_back("namespace " + std::to_string(ns.id_) +
                       " has no mount index entries");
    }
  }

  std::function<void(const Mount&)> check_tree = [&](const Mount& mount) {
    if (!visited.insert(&mount).second) {
      errors.push_back("mount " + std::to_string(mount.id_) +
                       " appears more than once in the mount tree");
      return;
    }
    const auto mount_it = mounts_.find(mount.id_);
    if (mount_it == mounts_.end() || mount_it->second.get() != &mount) {
      errors.push_back("mount " + std::to_string(mount.id_) +
                       " is missing from the model index");
    }
    if (mount.ns_ == nullptr ||
        namespaces_.find(mount.ns_->id()) == namespaces_.end()) {
      errors.push_back("mount " + std::to_string(mount.id_) +
                       " references an unknown namespace");
    } else if (mount.ns_->findMount(mount.id_) != &mount) {
      errors.push_back("mount " + std::to_string(mount.id_) +
                       " is missing from its namespace index");
    }
    if (mount.unbindable_ &&
        (mount.group_ != kNoPeerGroup || mount.master_ != kNoPeerGroup)) {
      errors.push_back("unbindable mount " + std::to_string(mount.id_) +
                       " has a peer-group or master relation");
    }
    if (mount.group_ != kNoPeerGroup) {
      const auto group_it = groups_.find(mount.group_);
      if (group_it == groups_.end()) {
        errors.push_back("mount " + std::to_string(mount.id_) +
                         " references an unknown peer group");
      } else {
        if (group_it->second.members.count(const_cast<Mount*>(&mount)) == 0) {
          errors.push_back("mount " + std::to_string(mount.id_) +
                           " is absent from its peer group member set");
        }
        if (group_it->second.master != mount.master_) {
          errors.push_back("mount " + std::to_string(mount.id_) +
                           " disagrees with its peer group's master");
        }
      }
    }
    if (mount.master_ != kNoPeerGroup &&
        groups_.find(mount.master_) == groups_.end()) {
      errors.push_back("mount " + std::to_string(mount.id_) +
                       " references an unknown master peer group");
    }

    for (const auto& entry : mount.mountpoints_) {
      if (entry.first.empty()) {
        errors.push_back("mount " + std::to_string(mount.id_) +
                         " has an empty mount-point key");
      }
      if (entry.second.empty()) {
        errors.push_back("mount " + std::to_string(mount.id_) +
                         " retains an empty mount-point stack");
      }
      for (Mount* child : entry.second) {
        if (child == nullptr || !child->alive_) {
          errors.push_back("mount " + std::to_string(mount.id_) +
                           " has a dead child in its mount-point stack");
          continue;
        }
        if (child->parent_ != &mount) {
          errors.push_back("mount " + std::to_string(child->id_) +
                           " has an incorrect parent pointer");
        }
        if (child->mount_point_ != entry.first) {
          errors.push_back("mount " + std::to_string(child->id_) +
                           " has an inconsistent mount-point key");
        }
        check_tree(*child);
      }
    }
  };

  for (const auto& ns_entry : namespaces_) {
    if (ns_entry.second->root_ != nullptr) {
      check_tree(*ns_entry.second->root_);
    }
  }
  if (visited.size() != mounts_.size()) {
    errors.push_back("model contains mounts that are not reachable from a "
                     "namespace root");
  }

  for (const auto& group_entry : groups_) {
    const PeerGroup& group = group_entry.second;
    if (group.id != group_entry.first) {
      errors.push_back("peer group id is inconsistent");
    }
    for (Mount* member : group.members) {
      if (member == nullptr || !member->alive_) {
        errors.push_back("peer group " + std::to_string(group.id) +
                         " contains a dead member");
      } else if (member->group_ != group.id) {
        errors.push_back("peer group " + std::to_string(group.id) +
                         " contains a mount with another group id");
      }
    }
    if (group.master != kNoPeerGroup &&
        groups_.find(group.master) == groups_.end()) {
      errors.push_back("peer group " + std::to_string(group.id) +
                       " references an unknown master");
    }
  }

  if (hasPropagationCycle()) {
    errors.push_back("peer-group master graph contains a cycle");
  }
  return errors;
}

bool MountPropagationModel::validate() const {
  return validationErrors().empty();
}

std::string MountPropagationModel::mountInfo() const {
  std::ostringstream out;
  for (const auto& entry : mounts_) {
    const Mount& mount = *entry.second;
    const MountId parent_id =
        mount.parent_ == nullptr ? kNoMount : mount.parent_->id();
    out << mount.id() << ' ' << parent_id << ' ' << mount.path();

    switch (mount.propagationType()) {
      case PropagationType::Private:
        out << " private";
        break;
      case PropagationType::Shared:
        out << " shared:" << mount.group_;
        break;
      case PropagationType::Slave:
        out << " master:" << mount.master_;
        break;
      case PropagationType::SharedAndSlave:
        out << " shared:" << mount.group_ << " master:" << mount.master_;
        break;
      case PropagationType::Unbindable:
        out << " unbindable";
        break;
    }
    out << " - " << mount.source() << ' ' << mount.fsType();
    if (mount.readOnly()) {
      out << " ro";
    } else {
      out << " rw";
    }
    out << '\n';
  }
  return out.str();
}

}  // namespace mountprop
