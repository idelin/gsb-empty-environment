#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mountprop {

using MountId = std::uint64_t;
using PeerGroupId = std::uint64_t;
using NamespaceId = std::uint64_t;
using EventId = std::uint64_t;

inline constexpr MountId kNoMount = 0;
inline constexpr PeerGroupId kNoPeerGroup = 0;
inline constexpr NamespaceId kNoNamespace = 0;

enum class PropagationType : std::uint8_t {
  Private,
  Shared,
  Slave,
  SharedAndSlave,
  Unbindable,
};

const char* toString(PropagationType type) noexcept;
std::string_view toStringView(PropagationType type) noexcept;

enum class ErrorCode : std::uint8_t {
  InvalidArgument,
  MountNotFound,
  NamespaceNotFound,
  NotTopmost,
  Busy,
  UnbindableSource,
  UnbindableTarget,
  PropagationCycle,
  CloneRejected,
  AlreadyRemoved,
  InternalInvariant,
};

class MountError : public std::runtime_error {
 public:
  MountError(ErrorCode code, const std::string& message);

  ErrorCode code() const noexcept { return code_; }

 private:
  ErrorCode code_;
};

struct MountOptions {
  std::string source = "none";
  std::string fs_type = "none";
  bool read_only = false;
};

enum class CloneMode : std::uint8_t {
  PreservePeerGroups,
  MakeSlave,
  MakePrivate,
  RejectUnbindable,
};

inline constexpr CloneMode kClonePreservingPeers = CloneMode::PreservePeerGroups;
inline constexpr CloneMode kCloneUnprivileged = CloneMode::MakeSlave;
inline constexpr CloneMode kClonePrivate = CloneMode::MakePrivate;

struct CloneOptions {
  CloneMode mode = CloneMode::PreservePeerGroups;
  bool reject_unbindable = false;
  std::string name;
};

class Mount;
class MountNamespace;
class MountPropagationModel;

class Mount {
 public:
  Mount(const Mount&) = delete;
  Mount& operator=(const Mount&) = delete;

  MountId id() const noexcept { return id_; }
  EventId eventId() const noexcept { return event_id_; }

  const std::string& name() const noexcept { return options_.source; }
  const std::string& source() const noexcept { return options_.source; }
  const std::string& device() const noexcept { return options_.source; }
  const std::string& fsType() const noexcept { return options_.fs_type; }
  bool readOnly() const noexcept { return options_.read_only; }
  const MountOptions& options() const noexcept { return options_; }

  const std::string& mountPoint() const noexcept { return mount_point_; }
  const std::string& mountpoint() const noexcept { return mount_point_; }
  std::string path() const;

  MountNamespace& mountNamespace();
  const MountNamespace& mountNamespace() const;
  MountNamespace& ns() { return mountNamespace(); }
  const MountNamespace& ns() const { return mountNamespace(); }

  Mount* parent() noexcept { return parent_; }
  const Mount* parent() const noexcept { return parent_; }
  MountId parentId() const noexcept {
    return parent_ == nullptr ? kNoMount : parent_->id_;
  }

  std::vector<Mount*> children() const;
  std::vector<Mount*> childrenAt(std::string_view mount_point) const;
  Mount* topChildAt(std::string_view mount_point) const;
  bool hasChildren() const noexcept;

  PropagationType propagationType() const noexcept;
  PropagationType getPropagationType() const noexcept { return propagationType(); }
  bool isPrivate() const noexcept;
  bool isShared() const noexcept;
  bool isSlave() const noexcept;
  bool isSharedAndSlave() const noexcept;
  bool isSharedSlave() const noexcept { return isSharedAndSlave(); }
  bool isUnbindable() const noexcept;
  bool isBindable() const noexcept { return !isUnbindable(); }

  std::optional<PeerGroupId> peerGroup() const noexcept;
  std::optional<PeerGroupId> masterGroup() const noexcept;
  std::optional<PeerGroupId> peerGroupId() const noexcept { return peerGroup(); }
  std::optional<PeerGroupId> masterPeerGroupId() const noexcept { return masterGroup(); }
  PeerGroupId groupId() const noexcept { return group_; }
  PeerGroupId masterGroupId() const noexcept { return master_; }
  PeerGroupId masterId() const noexcept { return master_; }

  Mount* master() noexcept;
  const Mount* master() const noexcept;
  std::vector<Mount*> peerGroupMembers() const;
  std::vector<Mount*> slaveMounts() const;

  std::string propagationName() const { return toString(propagationType()); }

 private:
  friend class MountNamespace;
  friend class MountPropagationModel;

  Mount(MountId id, MountNamespace* ns, Mount* parent, std::string mount_point,
        MountOptions options, EventId event_id);

  MountId id_ = kNoMount;
  MountNamespace* ns_ = nullptr;
  Mount* parent_ = nullptr;
  std::string mount_point_;
  MountOptions options_;
  PeerGroupId group_ = kNoPeerGroup;
  PeerGroupId master_ = kNoPeerGroup;
  bool unbindable_ = false;
  EventId event_id_ = 0;
  bool alive_ = true;
  std::map<std::string, std::vector<Mount*>, std::less<>> mountpoints_;
};

class MountNamespace {
 public:
  MountNamespace(const MountNamespace&) = delete;
  MountNamespace& operator=(const MountNamespace&) = delete;

  NamespaceId id() const noexcept { return id_; }
  const std::string& name() const noexcept { return name_; }
  bool privileged() const noexcept { return privileged_; }
  MountPropagationModel& model() { return *model_; }
  const MountPropagationModel& model() const { return *model_; }

  Mount& root();
  const Mount& root() const;
  Mount& rootMount() { return root(); }
  const Mount& rootMount() const { return root(); }

  Mount* findMount(MountId id) const;
  Mount* findByPath(std::string_view path) const;
  bool contains(const Mount* mount) const noexcept;

  std::vector<Mount*> mounts() const;
  std::size_t mountCount() const noexcept { return mounts_.size(); }

  std::string dump() const;

 private:
  friend class MountPropagationModel;
  friend class Mount;

  MountNamespace(NamespaceId id, std::string name, bool privileged,
                 MountPropagationModel* model);

  NamespaceId id_ = kNoNamespace;
  std::string name_;
  bool privileged_ = true;
  MountPropagationModel* model_ = nullptr;
  Mount* root_ = nullptr;
  std::map<MountId, Mount*> mounts_;
};

class MountPropagationModel {
 public:
  MountPropagationModel();
  ~MountPropagationModel();

  MountPropagationModel(const MountPropagationModel&) = delete;
  MountPropagationModel& operator=(const MountPropagationModel&) = delete;
  MountPropagationModel(MountPropagationModel&&) noexcept;
  MountPropagationModel& operator=(MountPropagationModel&&) noexcept;

  MountNamespace& createNamespace(std::string name = {});
  MountNamespace& createNamespace(std::string name, const MountOptions& root_options);
  MountNamespace& newNamespace(std::string name = {}) { return createNamespace(std::move(name)); }
  MountNamespace& addNamespace(std::string name = {}) { return createNamespace(std::move(name)); }

  MountNamespace* findNamespace(NamespaceId id) const;
  std::vector<MountNamespace*> namespaces() const;
  std::size_t namespaceCount() const noexcept;
  bool removeNamespace(NamespaceId id);

  Mount& mount(Mount& parent, std::string mount_point,
               std::string source = "none", std::string fs_type = "none",
               bool read_only = false);
  Mount& mount(Mount& parent, std::string mount_point, const MountOptions& options);
  Mount& mountChild(Mount& parent, std::string mount_point,
                    std::string source = "none", std::string fs_type = "none",
                    bool read_only = false);
  Mount& addMount(Mount& parent, std::string mount_point,
                  std::string source = "none", std::string fs_type = "none",
                  bool read_only = false);
  Mount& submount(Mount& parent, std::string mount_point,
                  std::string source = "none", std::string fs_type = "none",
                  bool read_only = false);

  Mount& bindMount(Mount& source, Mount& destination_parent,
                   std::string mount_point, bool recursive = false);
  Mount& bindMountAt(Mount& source, Mount& destination_parent,
                     std::string mount_point, bool recursive = false) {
    return bindMount(source, destination_parent, std::move(mount_point),
                     recursive);
  }
  Mount& bindMount(Mount& source, Mount& destination);
  Mount& bindMountTo(Mount& source, Mount& destination,
                     bool recursive = false);
  Mount& bind(Mount& source, Mount& destination_parent,
              std::string mount_point, bool recursive = false) {
    return bindMount(source, destination_parent, std::move(mount_point), recursive);
  }
  Mount& bind(Mount& source, Mount& destination) {
    return bindMount(source, destination);
  }
  Mount& bindTo(Mount& source, Mount& destination, bool recursive = false) {
    return bindMountTo(source, destination, recursive);
  }

  void makeShared(Mount& mount, bool recursive = false);
  void makeSlave(Mount& mount, bool recursive = false);
  void makePrivate(Mount& mount, bool recursive = false);
  void makeUnbindable(Mount& mount, bool recursive = false);
  void makeRShared(Mount& mount) { makeShared(mount, true); }
  void makeRSlave(Mount& mount) { makeSlave(mount, true); }
  void makeRPrivate(Mount& mount) { makePrivate(mount, true); }
  void makeRUnbindable(Mount& mount) { makeUnbindable(mount, true); }
  void setPropagation(Mount& mount, PropagationType type, bool recursive = false);
  void setPropagationType(Mount& mount, PropagationType type,
                          bool recursive = false) {
    setPropagation(mount, type, recursive);
  }
  void setShared(Mount& mount, bool recursive = false) {
    makeShared(mount, recursive);
  }
  void setSlave(Mount& mount, bool recursive = false) {
    makeSlave(mount, recursive);
  }
  void setPrivate(Mount& mount, bool recursive = false) {
    makePrivate(mount, recursive);
  }
  void setUnbindable(Mount& mount, bool recursive = false) {
    makeUnbindable(mount, recursive);
  }

  std::vector<MountId> unmount(Mount& mount, bool recursive = false);
  std::vector<MountId> umount(Mount& mount, bool recursive = false) {
    return unmount(mount, recursive);
  }
  std::vector<MountId> unmountRecursive(Mount& mount) {
    return unmount(mount, true);
  }
  std::vector<MountId> unmount(MountNamespace& ns, std::string_view path,
                               bool recursive = false);
  std::vector<MountId> umount(MountNamespace& ns, std::string_view path,
                              bool recursive = false) {
    return unmount(ns, path, recursive);
  }

  MountNamespace& cloneNamespace(const MountNamespace& source,
                                 const CloneOptions& options = {});
  MountNamespace& cloneNamespace(const MountNamespace& source, CloneMode mode);
  MountNamespace& cloneMountNamespace(const MountNamespace& source,
                                      const CloneOptions& options = {}) {
    return cloneNamespace(source, options);
  }
  MountNamespace& clone(const MountNamespace& source) { return cloneNamespace(source); }
  MountNamespace& cloneNamespaceAsSlave(const MountNamespace& source,
                                        std::string name = {});
  MountNamespace& cloneNamespacePrivate(const MountNamespace& source,
                                        std::string name = {});
  MountNamespace& cloneNamespaceRejectingUnbindable(const MountNamespace& source,
                                                    std::string name = {});

  Mount* findMount(MountId id) const;
  Mount* findByPath(const MountNamespace& ns, std::string_view path) const;
  std::vector<Mount*> allMounts() const;
  std::vector<Mount*> peerGroupMembers(PeerGroupId group) const;
  std::vector<Mount*> slavesOf(PeerGroupId group) const;

  PropagationType propagationType(const Mount& mount) const {
    return mount.propagationType();
  }

  bool validate() const;
  std::vector<std::string> validationErrors() const;
  bool hasPropagationCycle() const;

  std::string mountInfo() const;
  std::string dump() const { return mountInfo(); }

 private:
  struct PeerGroup {
    PeerGroupId id = kNoPeerGroup;
    PeerGroupId master = kNoPeerGroup;
    std::set<Mount*> members;
  };

  struct ChildState {
    PeerGroupId group = kNoPeerGroup;
    PeerGroupId master = kNoPeerGroup;
    bool unbindable = false;
  };

  struct DestinationLevel {
    std::vector<Mount*> parents;
    ChildState state;
  };

  struct PlannedNode {
    Mount* parent = nullptr;
    std::string mount_point;
    MountOptions options;
    EventId event_id = 0;
    ChildState state;
    std::vector<PlannedNode> children;
  };

  friend class Mount;

  static std::string normalizeMountPoint(std::string_view path);

  MountNamespace& createNamespaceImpl(std::string name,
                                      const MountOptions& root_options,
                                      bool privileged);
  Mount& createMountRaw(Mount& parent, std::string mount_point,
                        const MountOptions& options, EventId event_id,
                        ChildState state);
  Mount& makeRootMount(MountNamespace& ns, const MountOptions& options);

  PeerGroup& ensureGroup(PeerGroupId group, PeerGroupId master = kNoPeerGroup);
  PeerGroupId allocateGroup(PeerGroupId master = kNoPeerGroup);
  void joinGroup(Mount& mount, PeerGroupId group, PeerGroupId master);
  void leaveGroup(Mount& mount);
  void pruneEmptyGroup(PeerGroupId group);
  void setMountState(Mount& mount, ChildState state);
  void removeMountTree(Mount& mount, std::vector<MountId>& removed);
  void removeMountNode(Mount& mount, std::vector<MountId>& removed);

  Mount* groupRepresentative(PeerGroupId group) const;
  std::vector<Mount*> mastersOf(PeerGroupId master) const;
  std::vector<Mount*> groupMembers(PeerGroupId group) const;
  bool groupCycle(PeerGroupId group, std::set<PeerGroupId>& visiting,
                  std::set<PeerGroupId>& done) const;

  std::vector<DestinationLevel> destinationLevels(
      Mount& destination_parent, const ChildState& first_level_state);

  std::vector<PlannedNode> planSingleMount(
      Mount& destination_parent, const std::string& mount_point,
      const MountOptions& options, const Mount& source, bool is_bind,
      bool recursive_bind);

  void executePlannedNodes(std::vector<PlannedNode>& nodes);

  std::vector<Mount*> collectUnmountTargets(Mount& target,
                                            bool require_topmost) const;
  void applyPropagationRecursive(Mount& mount, PropagationType type, bool recursive);
  void applyPropagation(Mount& mount, PropagationType type);

  void collectUnbindableCloneRejections(const Mount& mount,
                                        std::vector<MountId>& ids) const;

  std::map<MountId, std::unique_ptr<Mount>> mounts_;
  std::vector<std::unique_ptr<Mount>> tombstones_;
  std::map<NamespaceId, std::unique_ptr<MountNamespace>> namespaces_;
  std::map<PeerGroupId, PeerGroup> groups_;
  MountId next_mount_id_ = 1;
  NamespaceId next_namespace_id_ = 1;
  PeerGroupId next_group_id_ = 1;
  EventId next_event_id_ = 1;
  std::uint64_t next_auto_namespace_ = 1;
};

using MountPropagationTree = MountPropagationModel;
using MountPropagationSimulator = MountPropagationModel;
using MountPropagationController = MountPropagationModel;
using MountStorageController = MountPropagationModel;
using MountPropagationGraph = MountPropagationModel;
using MountNamespaceTree = MountPropagationModel;
using PropagationModel = MountPropagationModel;
using MountTree = MountPropagationModel;
using MountNode = Mount;
using Namespace = MountNamespace;

}  // namespace mountprop

namespace mount_propagation = mountprop;
