#include "mountguard/types.hpp"

namespace mountguard {

const char* to_string(Severity severity) noexcept {
  switch (severity) {
    case Severity::kInfo:
      return "info";
    case Severity::kWarning:
      return "warning";
    case Severity::kHigh:
      return "high";
    case Severity::kCritical:
      return "critical";
  }
  return "unknown";
}

const char* to_string(DiagnosticCode code) noexcept {
  switch (code) {
    case DiagnosticCode::kEmptySnapshot:
      return "empty_snapshot";
    case DiagnosticCode::kDuplicateMountId:
      return "duplicate_mount_id";
    case DiagnosticCode::kInvalidMountId:
      return "invalid_mount_id";
    case DiagnosticCode::kMissingParent:
      return "missing_parent";
    case DiagnosticCode::kMountPointOutsideParent:
      return "mount_point_outside_parent";
    case DiagnosticCode::kMountCycle:
      return "mount_cycle";
    case DiagnosticCode::kMissingRoot:
      return "missing_root";
    case DiagnosticCode::kMultipleRoots:
      return "multiple_roots";
    case DiagnosticCode::kOrphanMount:
      return "orphan_mount";
    case DiagnosticCode::kInvalidMountPoint:
      return "invalid_mount_point";
    case DiagnosticCode::kInvalidRootPath:
      return "invalid_root_path";
    case DiagnosticCode::kInvalidNamespace:
      return "invalid_namespace";
    case DiagnosticCode::kDuplicateNamespace:
      return "duplicate_namespace";
    case DiagnosticCode::kInvalidMaskedPath:
      return "invalid_masked_path";
  }
  return "unknown";
}

const char* to_string(FindingCode code) noexcept {
  switch (code) {
    case FindingCode::kOperationRejected:
      return "operation_rejected";
    case FindingCode::kUnbindableBindDenied:
      return "unbindable_bind_denied";
    case FindingCode::kSharedPeerLeak:
      return "shared_peer_leak";
    case FindingCode::kCrossTenantLeak:
      return "cross_tenant_leak";
    case FindingCode::kHostToTenantPropagation:
      return "host_to_tenant_propagation";
    case FindingCode::kSharedPeerGroupAcrossNamespaces:
      return "shared_peer_group_across_namespaces";
    case FindingCode::kPeerGroupRootMismatch:
      return "peer_group_root_mismatch";
    case FindingCode::kDanglingMaster:
      return "dangling_master";
    case FindingCode::kPropagationCycle:
      return "propagation_cycle";
    case FindingCode::kPropagationLimitExceeded:
      return "propagation_limit_exceeded";
    case FindingCode::kReadOnlyBindMissingRemount:
      return "read_only_bind_missing_remount";
    case FindingCode::kRemountMissingFlag:
      return "remount_missing_flag";
    case FindingCode::kSensitivePathExposed:
      return "sensitive_path_exposed";
    case FindingCode::kSensitivePathUnmasked:
      return "sensitive_path_unmasked";
    case FindingCode::kMaskNotEffective:
      return "mask_not_effective";
    case FindingCode::kMaskShadowed:
      return "mask_shadowed";
    case FindingCode::kMaskBypassedBySubpath:
      return "mask_bypassed_by_subpath";
    case FindingCode::kPivotOldRootNotDetached:
      return "pivot_old_root_not_detached";
  }
  return "unknown";
}

}  // namespace mountguard
