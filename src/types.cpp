#include "usns_audit/types.hpp"

namespace usns_audit {

const char* audit_code_name(AuditCode code) noexcept {
  switch (code) {
    case AuditCode::Ok:
      return "Ok";
    case AuditCode::SyntaxError:
      return "SyntaxError";
    case AuditCode::EmptyMap:
      return "EmptyMap";
    case AuditCode::TooManyEntries:
      return "TooManyEntries";
    case AuditCode::ZeroLength:
      return "ZeroLength";
    case AuditCode::InsideWrapAround:
      return "InsideWrapAround";
    case AuditCode::OutsideWrapAround:
      return "OutsideWrapAround";
    case AuditCode::InvalidIdCovered:
      return "InvalidIdCovered";
    case AuditCode::InsideOverlap:
      return "InsideOverlap";
    case AuditCode::OutsideOverlap:
      return "OutsideOverlap";
    case AuditCode::DuplicateNamespaceId:
      return "DuplicateNamespaceId";
    case AuditCode::NoRoot:
      return "NoRoot";
    case AuditCode::MultipleRoots:
      return "MultipleRoots";
    case AuditCode::DanglingParent:
      return "DanglingParent";
    case AuditCode::ParentCycle:
      return "ParentCycle";
    case AuditCode::DepthExceeded:
      return "DepthExceeded";
    case AuditCode::ParentCoverageViolation:
      return "ParentCoverageViolation";
    case AuditCode::SetgroupsRequired:
      return "SetgroupsRequired";
    case AuditCode::UnprivilegedGidRestriction:
      return "UnprivilegedGidRestriction";
    case AuditCode::ProtectedHostIdLeak:
      return "ProtectedHostIdLeak";
    case AuditCode::TenantPoolViolation:
      return "TenantPoolViolation";
    case AuditCode::CrossTenantOverlap:
      return "CrossTenantOverlap";
  }
  return "Unknown";
}

bool AuditResult::has_code(AuditCode code) const noexcept {
  for (const AuditIssue& issue : issues) {
    if (issue.code == code) {
      return true;
    }
  }
  return false;
}

}  // namespace usns_audit
