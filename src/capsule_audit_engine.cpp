#include "capsule_audit/capsule_audit_engine.hpp"

namespace capsule_audit {

CapsuleAuditResult audit_update_capsule(const CapsuleAuditRequest& request) {
    CapsuleAuditResult result;

    if (request.memory == nullptr || request.layout == nullptr ||
        request.allowed_guids.empty() || request.root_sg_address == 0) {
        result.status = AuditStatus::InvalidArgument;
        return result;
    }

    result.walk = walk_sg_list(*request.memory,
                               request.root_sg_address,
                               request.policy);
    if (result.walk.status != AuditStatus::Ok) {
        result.status = result.walk.status;
        return result;
    }

    result.fence = audit_fences(*request.layout,
                                *request.memory,
                                result.walk,
                                request.staging_target);
    if (result.fence.status != AuditStatus::Ok) {
        result.status = result.fence.status;
        return result;
    }

    result.capsule = audit_capsule(*request.memory,
                                   result.walk,
                                   request.allowed_guids,
                                   request.policy);
    if (result.capsule.status != AuditStatus::Ok) {
        result.status = result.capsule.status;
        return result;
    }

    GatheredStream stream(*request.memory,
                          result.walk.data_blocks,
                          result.walk.total_bytes);
    if (!stream.reassemble(result.reassembled_capsule)) {
        result.status = AuditStatus::MemoryNotBacked;
        return result;
    }

    result.status = AuditStatus::Ok;
    return result;
}

}  // namespace capsule_audit
