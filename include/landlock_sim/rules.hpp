#ifndef LANDLOCK_SIM_RULES_HPP
#define LANDLOCK_SIM_RULES_HPP

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "landlock_sim/access.hpp"
#include "landlock_sim/result.hpp"
#include "landlock_sim/tree.hpp"

namespace landlock_sim {

struct PathRule {
  NodeId node = kInvalidNode;
  AccessMask allowed_access = 0u;
};

struct LayerSpec {
  AbiVersion abi = AbiVersion::kV4;
  AccessMask handled_access_fs = 0u;
  std::vector<PathRule> rules;
};

class Layer {
 public:
  AbiVersion abi() const noexcept { return abi_; }
  AccessMask handled_access_fs() const noexcept { return handled_access_fs_; }
  const std::map<NodeId, AccessMask>& grants() const noexcept { return grants_; }

  bool handles_any_fs() const noexcept { return handled_access_fs_ != 0u; }
  bool enforces_refer() const noexcept { return handles_any_fs(); }
  bool can_grant_refer() const noexcept {
    return abi_ != AbiVersion::kV1 && has(handled_access_fs_, FsAccess::kRefer);
  }

  AccessMask rules_on_chain(const std::vector<NodeId>& chain) const noexcept;
  AccessMask effective_mask_on_chain(
      const std::vector<NodeId>& chain) const noexcept;

  static Result<Layer> create(const FsTree& tree, const LayerSpec& spec);

 private:
  AbiVersion abi_ = AbiVersion::kV1;
  AccessMask handled_access_fs_ = 0u;
  std::map<NodeId, AccessMask> grants_;
};

enum class Operation {
  kReadFile,
  kWriteFile,
  kExecute,
  kReadDir,
  kTruncate,
  kRemoveFile,
  kRemoveDir,
  kMakeChar,
  kMakeDir,
  kMakeReg,
  kMakeSock,
  kMakeFifo,
  kMakeBlock,
  kMakeSym,
  kRename,
  kLink,
};

std::string to_string(Operation operation) noexcept;
bool is_make_operation(Operation operation) noexcept;
bool is_remove_operation(Operation operation) noexcept;

struct OperationRequest {
  Operation operation = Operation::kReadFile;
  std::string source;
  std::string destination;
  bool follow_final_symlink = true;
};

enum class CheckSite {
  kObject,
  kSourceParent,
  kDestinationParent,
};

std::string to_string(CheckSite site) noexcept;

struct SiteCheck {
  CheckSite site = CheckSite::kObject;
  std::string path;
  AccessMask requested = 0u;
  AccessMask default_allowed = 0u;
  AccessMask explicitly_granted = 0u;
  AccessMask denied = 0u;

  bool passed() const noexcept { return denied == 0u; }
};

struct LayerDecision {
  std::size_t index = 0;
  AbiVersion abi = AbiVersion::kV1;
  AccessMask handled_access_fs = 0u;
  std::vector<SiteCheck> sites;
  AccessMask escalation_gain = 0u;
  std::string escalation_detail;

  bool passed() const noexcept;
  AccessMask denied_access() const noexcept;
  bool handled_bit(FsAccess access) const noexcept;
};

struct Decision {
  bool allowed = false;
  std::string operation;
  std::string source;
  std::string destination;
  std::vector<LayerDecision> layers;

  bool has_failed_layer() const noexcept;
  std::optional<std::size_t> first_failed_layer() const noexcept;
  std::vector<std::size_t> permissive_layers_for(AccessMask access) const;
  std::string to_string() const;
};

class Domain {
 public:
  Domain() = default;

  static Result<Domain> create_root(const FsTree& tree, const LayerSpec& spec);
  Result<Domain> nest(const FsTree& tree, const LayerSpec& spec) const;

  Result<Decision> check(const FsTree& tree,
                         const OperationRequest& request) const;
  Result<Decision> check_path(const FsTree& tree,
                              std::string_view path,
                              AccessMask access,
                              ResolveMode final_symlink =
                                  ResolveMode::kFollowFinalSymlink) const;

  const std::vector<Layer>& layers() const noexcept { return layers_; }

 private:
  explicit Domain(std::vector<Layer> layers) : layers_(std::move(layers)) {}

  std::vector<Layer> layers_;
};

}  // namespace landlock_sim

#endif  // LANDLOCK_SIM_RULES_HPP
