#include "jfsverify/diagnostics.hpp"

#include <sstream>

namespace jfsverify {

const char* severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info:    return "INFO";
        case Severity::Warning: return "WARN";
        case Severity::Error:   return "ERROR";
    }
    return "UNKNOWN";
}

const char* issue_code_name(IssueCode code) {
    switch (code) {
        case IssueCode::Ok:                        return "OK";
        case IssueCode::SbTruncated:               return "SB_TRUNCATED";
        case IssueCode::SbMagicInvalid:            return "SB_MAGIC_INVALID";
        case IssueCode::SbFieldInvalid:            return "SB_FIELD_INVALID";
        case IssueCode::SbBackupMissing:           return "SB_BACKUP_MISSING";
        case IssueCode::SbBackupMismatch:          return "SB_BACKUP_MISMATCH";
        case IssueCode::NodeTruncated:             return "NODE_TRUNCATED";
        case IssueCode::BadFlag:                   return "BAD_FLAG";
        case IssueCode::BadNextIndex:              return "BAD_NEXTINDEX";
        case IssueCode::SlotCountExceeded:         return "SLOT_COUNT_EXCEEDED";
        case IssueCode::XadDecodeRange:            return "XAD_DECODE_RANGE";
        case IssueCode::XadLogicalOverflow:        return "XAD_LOGICAL_OVERFLOW";
        case IssueCode::XadPhysicalOverflow:        return "XAD_PHYSICAL_OVERFLOW";
        case IssueCode::XadPhysicalOutOfImage:     return "XAD_PHYSICAL_OUT_OF_IMAGE";
        case IssueCode::XadAddressSpaceExceeded:   return "XAD_ADDRESS_SPACE_EXCEEDED";
        case IssueCode::KeyOrderViolation:         return "KEY_ORDER_VIOLATION";
        case IssueCode::ExtentOverlapInNode:       return "EXTENT_OVERLAP_IN_NODE";
        case IssueCode::ChildKeyOutOfBounds:       return "CHILD_KEY_OUT_OF_BOUNDS";
        case IssueCode::SeparatorKeyMismatch:      return "SEPARATOR_KEY_MISMATCH";
        case IssueCode::ChildNodeOutOfRange:        return "CHILD_NODE_OUT_OF_RANGE";
        case IssueCode::ChildNodeFlagMismatch:     return "CHILD_NODE_FLAG_MISMATCH";
        case IssueCode::TreeDepthExceeded:         return "TREE_DEPTH_EXCEEDED";
        case IssueCode::NodeBudgetExceeded:        return "NODE_BUDGET_EXCEEDED";
        case IssueCode::StructuralCycle:           return "STRUCTURAL_CYCLE";
        case IssueCode::NodeSelfMismatch:          return "NODE_SELF_MISMATCH";
        case IssueCode::LeafChainCycle:            return "LEAF_CHAIN_CYCLE";
        case IssueCode::LeafChainTargetMissing:    return "LEAF_CHAIN_TARGET_MISSING";
        case IssueCode::LeafChainLinkMismatch:     return "LEAF_CHAIN_LINK_MISMATCH";
        case IssueCode::LeafChainTerminatorInvalid:return "LEAF_CHAIN_TERMINATOR_INVALID";
        case IssueCode::LeafChainIncomplete:       return "LEAF_CHAIN_INCOMPLETE";
        case IssueCode::PhysicalExtentOverlap:     return "PHYSICAL_EXTENT_OVERLAP";
        case IssueCode::ExtentHitsMetadata:        return "EXTENT_HITS_METADATA";
        case IssueCode::DmapTruncated:            return "DMAP_TRUNCATED";
        case IssueCode::DmapBadGeometry:           return "DMAP_BAD_GEOMETRY";
        case IssueCode::DmapNfreeMismatch:          return "DMAP_NFREE_MISMATCH";
        case IssueCode::DmapBitmapCopyDiverged:    return "DMAP_BITMAP_COPY_DIVERGED";
        case IssueCode::DmapStreeMismatch:         return "DMAP_STREE_MISMATCH";
        case IssueCode::DmapBlockUncovered:        return "DMAP_BLOCK_UNCOVERED";
        case IssueCode::DmapBlockFreeReference:    return "DMAP_BLOCK_FREE_REFERENCE";
        case IssueCode::ImageReadFailed:           return "IMAGE_READ_FAILED";
        case IssueCode::PlanInvalid:               return "PLAN_INVALID";
    }
    return "UNKNOWN_CODE";
}

std::string Issue::format() const {
    std::ostringstream out;
    out << '[' << severity_name(severity) << "] " << issue_code_name(code);
    if (!context.empty()) {
        out << " (" << context << ')';
    }
    out << ": " << message;
    return out.str();
}

void Report::add(Severity severity, IssueCode code, std::string message,
                 std::string context) {
    issues_.push_back(Issue{severity, code, std::move(message), std::move(context)});
}

void Report::error(IssueCode code, std::string message, std::string context) {
    add(Severity::Error, code, std::move(message), std::move(context));
}

void Report::warning(IssueCode code, std::string message, std::string context) {
    add(Severity::Warning, code, std::move(message), std::move(context));
}

void Report::info(IssueCode code, std::string message, std::string context) {
    add(Severity::Info, code, std::move(message), std::move(context));
}

bool Report::ok() const noexcept {
    for (const Issue& issue : issues_) {
        if (issue.severity == Severity::Error) {
            return false;
        }
    }
    return true;
}

std::size_t Report::error_count() const noexcept {
    std::size_t count = 0;
    for (const Issue& issue : issues_) {
        if (issue.severity == Severity::Error) {
            ++count;
        }
    }
    return count;
}

std::size_t Report::warning_count() const noexcept {
    std::size_t count = 0;
    for (const Issue& issue : issues_) {
        if (issue.severity == Severity::Warning) {
            ++count;
        }
    }
    return count;
}

bool Report::has_code(IssueCode code) const {
    for (const Issue& issue : issues_) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

bool Report::has_code_with_context(IssueCode code,
                                  const std::string& context_fragment) const {
    for (const Issue& issue : issues_) {
        if (issue.code == code &&
            issue.context.find(context_fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool Report::has_code_with_text(IssueCode code,
                                const std::string& text_fragment) const {
    for (const Issue& issue : issues_) {
        if (issue.code != code) {
            continue;
        }
        if (issue.message.find(text_fragment) != std::string::npos ||
            issue.context.find(text_fragment) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string Report::format() const {
    std::ostringstream out;
    if (issues_.empty()) {
        out << "jfsverify: no inconsistencies found\n";
        return out.str();
    }
    for (const Issue& issue : issues_) {
        out << issue.format() << '\n';
    }
    out << "jfsverify: " << error_count() << " error(s), "
        << warning_count() << " warning(s)\n";
    return out.str();
}

}  // namespace jfsverify
