#include "te_integrity/adjudicator.hpp"

#include "te_integrity/sha256.hpp"

#include <string>
#include <utility>

namespace te_integrity {
namespace {

Decision make_decision(bool allowed,
                       ErrorCode code,
                       std::string reason,
                       std::string canonical_path = {}) {
    Decision decision;
    decision.allowed = allowed;
    decision.code = code;
    decision.reason = std::move(reason);
    decision.canonical_path = std::move(canonical_path);
    return decision;
}

Decision fail_or_continue(const PolicySnapshot& policy,
                          ErrorCode code,
                          const std::string& reason,
                          std::string canonical_path) {
    if (policy.enabled(PolicyFlag::STOP_ON_CHKFAIL)) {
        return make_decision(false, code, reason, std::move(canonical_path));
    }
    return make_decision(true,
                         code,
                         "STOP_ON_CHKFAIL is disabled; integrity failure tolerated: " +
                             reason,
                         std::move(canonical_path));
}

Decision compare_snapshot(const TsdEntry& entry,
                          const FileSnapshot& snapshot,
                          const PolicySnapshot& policy,
                          std::string canonical_path) {
    if (!snapshot.regular_file) {
        return fail_or_continue(policy,
                                ErrorCode::NotRegularFile,
                                "policy subject is not a regular file",
                                std::move(canonical_path));
    }

    if (snapshot.size != entry.size) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataMismatch,
                                "file size differs from the signed TSD record",
                                std::move(canonical_path));
    }

    if (!snapshot.owner_known) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataUnavailable,
                                "owner metadata is unavailable from the file probe",
                                std::move(canonical_path));
    }
    if (snapshot.owner != entry.owner) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataMismatch,
                                "file owner differs from the signed TSD record",
                                std::move(canonical_path));
    }

    if (!snapshot.group_known) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataUnavailable,
                                "group metadata is unavailable from the file probe",
                                std::move(canonical_path));
    }
    if (snapshot.group != entry.group) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataMismatch,
                                "file group differs from the signed TSD record",
                                std::move(canonical_path));
    }

    const std::uint16_t expected_permissions = entry.mode & 0777u;
    const std::uint16_t actual_permissions = snapshot.mode & 0777u;
    if (actual_permissions != expected_permissions) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataMismatch,
                                "file permission bits differ from the signed TSD record",
                                std::move(canonical_path));
    }

    if (!snapshot.special_bits_known) {
        return fail_or_continue(policy,
                                ErrorCode::MetadataUnavailable,
                                "SUID/SGID bits cannot be verified by the file probe",
                                std::move(canonical_path));
    }
    const std::uint16_t expected_special = entry.mode & 07000u;
    const std::uint16_t actual_special = snapshot.mode & 07000u;
    if (actual_special != expected_special) {
        return fail_or_continue(policy,
                                ErrorCode::SuidMismatch,
                                "SUID/SGID state differs from the signed TSD record",
                                std::move(canonical_path));
    }

    if (!constant_time_hex_equal(snapshot.sha256, entry.sha256)) {
        return fail_or_continue(policy,
                                ErrorCode::DigestMismatch,
                                "file SHA-256 differs from the signed TSD record",
                                std::move(canonical_path));
    }

    return make_decision(true,
                         ErrorCode::Ok,
                         "integrity policy accepted the operation",
                         std::move(canonical_path));
}

}

const char* to_string(AdjudicationOperation operation) noexcept {
    switch (operation) {
    case AdjudicationOperation::Execute:
        return "EXECUTE";
    case AdjudicationOperation::LoadSharedLibrary:
        return "LOAD_SHARED_LIBRARY";
    case AdjudicationOperation::OpenScript:
        return "OPEN_SCRIPT";
    }
    return "UNKNOWN_OPERATION";
}

PolicyFlag check_flag_for(AdjudicationOperation operation) noexcept {
    switch (operation) {
    case AdjudicationOperation::Execute:
        return PolicyFlag::CHKEXEC;
    case AdjudicationOperation::LoadSharedLibrary:
        return PolicyFlag::CHKSHLIB;
    case AdjudicationOperation::OpenScript:
        return PolicyFlag::CHKSCRIPT;
    }
    return PolicyFlag::CHKEXEC;
}

Adjudicator::Adjudicator(const PolicyState& policy,
                         const TsdDatabase& database,
                         FileInspector inspector)
    : policy_(policy), database_(database), inspector_(std::move(inspector)) {}

Decision Adjudicator::adjudicate(AdjudicationOperation operation,
                                 std::string_view path) const {
    if (!inspector_) {
        return make_decision(false,
                             ErrorCode::InvalidArgument,
                             "file inspector is not configured");
    }

    const PolicySnapshot policy = policy_.snapshot();
    const PolicyFlag required_check = check_flag_for(operation);
    if (!policy.enabled(required_check)) {
        return make_decision(true,
                             ErrorCode::CheckDisabled,
                             std::string(to_string(required_check)) +
                                 " is disabled by policy");
    }

    std::string canonical_path;
    Status path_status =
        database_.path_guard().resolve(path, true, canonical_path);
    if (!path_status.ok()) {
        return make_decision(false,
                             path_status.code,
                             path_status.message,
                             canonical_path);
    }

    TsdEntry entry;
    if (!database_.lookup(canonical_path, entry)) {
        if (policy.enabled(PolicyFlag::STOP_UNTRUSTED)) {
            return make_decision(false,
                                 ErrorCode::NotInTsd,
                                 "path is not present in the signed TSD database",
                                 std::move(canonical_path));
        }
        return make_decision(true,
                             ErrorCode::NotInTsd,
                             "STOP_UNTRUSTED is disabled; non-TSD path is tolerated",
                             std::move(canonical_path));
    }

    if (!entry.signature_trusted && policy.enabled(PolicyFlag::STOP_UNTRUSTED)) {
        return make_decision(false,
                             ErrorCode::Untrusted,
                             "TSD entry signature is not trusted",
                             std::move(canonical_path));
    }

    FileSnapshot snapshot;
    Status inspection_status = inspector_(canonical_path, snapshot);
    if (!inspection_status.ok()) {
        return fail_or_continue(policy,
                                inspection_status.code,
                                inspection_status.message,
                                std::move(canonical_path));
    }

    return compare_snapshot(entry, snapshot, policy, std::move(canonical_path));
}

}
