#ifndef JFSVERIFY_DIAGNOSTICS_HPP
#define JFSVERIFY_DIAGNOSTICS_HPP

#include <cstddef>
#include <string>
#include <vector>

namespace jfsverify {

enum class Severity {
    Info,
    Warning,
    Error
};

const char* severity_name(Severity severity);

// Stable machine-readable issue codes.  Every code corresponds to a
// concrete on-disk consistency rule enforced by the verifier.
enum class IssueCode {
    Ok = 0,

    // Superblock
    SbTruncated,
    SbMagicInvalid,
    SbFieldInvalid,
    SbBackupMissing,
    SbBackupMismatch,

    // Generic structural decoding
    NodeTruncated,
    BadFlag,
    BadNextIndex,
    SlotCountExceeded,
    XadDecodeRange,

    // XTree entries / nodes
    XadLogicalOverflow,
    XadPhysicalOverflow,
    XadPhysicalOutOfImage,
    XadAddressSpaceExceeded,
    KeyOrderViolation,
    ExtentOverlapInNode,
    ChildKeyOutOfBounds,
    SeparatorKeyMismatch,
    ChildNodeOutOfRange,
    ChildNodeFlagMismatch,
    TreeDepthExceeded,
    NodeBudgetExceeded,
    StructuralCycle,
    NodeSelfMismatch,

    // Leaf sibling chain
    LeafChainCycle,
    LeafChainTargetMissing,
    LeafChainLinkMismatch,
    LeafChainTerminatorInvalid,
    LeafChainIncomplete,

    // Cross-tree / cross-inode physical allocation
    PhysicalExtentOverlap,
    ExtentHitsMetadata,

    // DMap
    DmapTruncated,
    DmapBadGeometry,
    DmapNfreeMismatch,
    DmapBitmapCopyDiverged,
    DmapStreeMismatch,
    DmapBlockUncovered,
    DmapBlockFreeReference,

    // Image / plan
    ImageReadFailed,
    PlanInvalid
};

const char* issue_code_name(IssueCode code);

struct Issue {
    Severity severity = Severity::Error;
    IssueCode code = IssueCode::Ok;
    std::string message;
    std::string context;

    std::string format() const;
};

class Report {
public:
    void add(Severity severity, IssueCode code, std::string message,
             std::string context = {});

    void error(IssueCode code, std::string message, std::string context = {});
    void warning(IssueCode code, std::string message, std::string context = {});
    void info(IssueCode code, std::string message, std::string context = {});

    const std::vector<Issue>& issues() const noexcept { return issues_; }

    bool ok() const noexcept;
    std::size_t error_count() const noexcept;
    std::size_t warning_count() const noexcept;

    bool has_code(IssueCode code) const;
    bool has_code_with_context(IssueCode code, const std::string& context_fragment) const;
    bool has_code_with_text(IssueCode code, const std::string& text_fragment) const;

    std::string format() const;

private:
    std::vector<Issue> issues_;
};

}  // namespace jfsverify

#endif  // JFSVERIFY_DIAGNOSTICS_HPP
