// spirv_audit - embeddable, C++17-only static admission checker for SPIR-V
// binaries consumed by graphics drivers / WebGPU backends.
//
// The library performs a defensive, fail-closed static audit of an
// untrusted SPIR-V module before it is handed to a real compiler/backend:
//   * header magic / version / schema / ID-bound policy checks
//   * instruction framing (wordCount == 0, instructions crossing EOF)
//   * logical section ordering and ID operand legality
//   * OpTypeStruct / OpTypePointer dependency graph cycle detection
//   * OpSelectionMerge / OpLoopMerge target and placement validation
//   * per-function CFG reachability and structured back-edge checks
//   * OpAccessChain constant-index bounds checking
//
// All graph/CFG walks are iterative and bounded by the input word count, so
// malicious cyclic type graphs cannot overflow the host stack through this
// checker. The library depends only on the C++17 standard library.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace spirv_audit {

// Stable diagnostic codes. New codes may be appended; existing numeric
// values are part of the API and must not be renumbered.
enum class IssueCode : std::uint32_t {
    None = 0,

    // ---- input / header -------------------------------------------------
    InputEmpty = 1,          // null pointer or zero-length input
    InputLengthNotWordAligned = 2, // byte size is not a multiple of 4
    StreamTooShortForHeader = 3,    // fewer than the 5 header words
    BadMagic = 4,            // magic word is neither native nor byte-swapped
    UnsupportedVersion = 5,  // version outside the accepted host policy
    BadSchema = 6,           // header schema word is non-zero
    BoundInvalid = 7,        // header bound is zero
    BoundTooLarge = 8,       // header bound exceeds the policy ceiling
    InternalError = 9,       // unexpected checker failure (defensive catch)

    // ---- instruction framing -------------------------------------------
    WordCountZero = 20,      // instruction header declares wordCount == 0
    InstructionTruncated = 21, // wordCount runs past the end of the stream

    // ---- IDs ------------------------------------------------------------
    IdZero = 30,             // an ID word is 0 (SPIR-V IDs are 1-based)
    ResultIdOutOfBound = 31, // defined result id >= header bound
    OperandIdOutOfBound = 32,// ID operand >= header bound
    DuplicateResultId = 33,  // same result id defined twice
    UndefinedIdReference = 34, // ID operand names no defined result/label

    // ---- logical layout -------------------------------------------------
    SectionOrderViolation = 40, // sections appear out of spec order

    // ---- type graph -----------------------------------------------------
    RecursiveTypeCycle = 50, // cycle through OpTypeStruct/OpTypePointer edges

    // ---- control flow ---------------------------------------------------
    MergeTargetNotLabel = 60,   // merge/continue target is not an OpLabel id
    MergeTargetWrongFunction = 61,
    MergeTargetSelf = 62,       // merge target is the header block itself
    MergePlacementInvalid = 63, // merge op is not immediately before terminator
    MergeConflict = 64,         // block carries more than one merge directive
    LoopContinueInvalid = 65,   // OpLoopMerge continue target invalid
    LoopContinueNotClosing = 66,// continue block does not branch to header
    BlockMissingTerminator = 67,
    LabelOutsideFunction = 68,
    BranchTargetWrongFunction = 69,
    UnreachableBlock = 70,
    IllegalBackEdge = 71,       // backward edge without an OpLoopMerge header
    UnreachableBackEdge = 72,   // back edge originating in a dead block

    // ---- access chains --------------------------------------------------
    AccessChainBadBase = 80,      // base id has no pointer type
    AccessChainTypeError = 81,     // index applied to a non-aggregate type
    AccessChainIndexOutOfBounds = 82,
    StructIndexNotConstant = 83,   // struct member index is not a constant
};

struct Issue {
    IssueCode code = IssueCode::None;

    // Stream word offset of the offending instruction header. Header-level
    // issues use word offset 0.
    std::uint32_t word_offset = 0;

    // 0-based ordinal of the offending instruction after the 5-word header;
    // UINT32_MAX when the issue is not tied to an instruction.
    std::uint32_t instruction_index = UINT32_MAX;

    // Known SPIR-V opcode mnemonic (empty for header/input issues).
    std::string opcode;

    // Human-readable, self-contained explanation including the offending
    // ids / limits.
    std::string detail;
};

struct AuditOptions {
    // Policy ceiling for the header ID bound. The checker allocates only
    // bounded, id-indexed state up to this value; larger bounds are rejected
    // before any allocation proportional to the bound is made.
    std::uint32_t max_id_bound = 1u << 20; // 1,048,576

    // Maximum number of issues collected in one report. The audit always
    // reaches a verdict; this only bounds report size on pathological input.
    std::uint32_t max_issues = 4096;

    // Accepted SPIR-V major/minor range for the header version word.
    std::uint32_t max_supported_major = 1;
    std::uint32_t max_supported_minor = 6; // SPIR-V 1.6
};

struct Report {
    // True iff no issue was recorded. Hosts should admit only when accepted.
    bool accepted = false;

    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t generator = 0;
    std::uint32_t bound = 0;
    std::uint32_t schema = 0;
    bool byte_swapped = false;
    std::uint32_t instruction_count = 0;

    std::vector<Issue> issues;

    bool has(IssueCode code) const;
    std::size_t count(IssueCode code) const;

    // First issue with the given code, or nullptr.
    const Issue* find(IssueCode code) const;
};

// Audit a raw SPIR-V byte buffer. The buffer is interpreted as a sequence of
// little-endian 32-bit words; a big-endian (byte-swapped magic) stream is
// detected and normalized automatically. `data` may be null only when size 0.
Report audit_bytes(const std::uint8_t* data, std::size_t size,
                   const AuditOptions& options = AuditOptions{});

// Convenience overload for byte containers.
Report audit_bytes(const std::vector<std::uint8_t>& bytes,
                   const AuditOptions& options = AuditOptions{});

// Audit an already-decoded word stream (host byte order is irrelevant because
// words are the SPIR-V integer values).
Report audit_words(const std::uint32_t* words, std::size_t word_count,
                   const AuditOptions& options = AuditOptions{});

// Read and audit a file. Returns a report with InputEmpty/InternalError if
// the file cannot be read.
Report audit_file(const std::string& path,
                  const AuditOptions& options = AuditOptions{});

// Stable short name for an issue code, e.g. "RecursiveTypeCycle".
const char* issue_code_name(IssueCode code);

// Decode a header version word into "major.minor" (e.g. 0x00010600 -> "1.6").
std::string version_to_string(std::uint32_t version);

} // namespace spirv_audit
