#include "spirv_audit/spirv_audit.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// The named opcode constants double as executable documentation of the
// specification numbering; not every name is referenced by a switch.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunused-const-variable"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#endif

namespace spirv_audit {

namespace {

constexpr std::uint32_t kMagicNumber = 0x07230203u;
constexpr std::uint32_t kByteSwappedMagic = 0x03022307u;
constexpr std::uint32_t kHeaderWords = 5;
constexpr std::uint32_t kNoIndex = std::numeric_limits<std::uint32_t>::max();

// Core SPIR-V opcodes used by the deep checks. Numeric values follow the
// SPIR-V specification opcode table (verified against SPIRV-Headers).
constexpr std::uint16_t kOpName = 5;
constexpr std::uint16_t kOpString = 7;
constexpr std::uint16_t kOpExtInstImport = 11;
constexpr std::uint16_t kOpExtInst = 12;
constexpr std::uint16_t kOpMemoryModel = 14;
constexpr std::uint16_t kOpEntryPoint = 15;
constexpr std::uint16_t kOpExecutionMode = 16;
constexpr std::uint16_t kOpCapability = 17;

constexpr std::uint16_t kOpTypeVoid = 19;
constexpr std::uint16_t kOpTypeBool = 20;
constexpr std::uint16_t kOpTypeInt = 21;
constexpr std::uint16_t kOpTypeFloat = 22;
constexpr std::uint16_t kOpTypeVector = 23;
constexpr std::uint16_t kOpTypeMatrix = 24;
constexpr std::uint16_t kOpTypeImage = 25;
constexpr std::uint16_t kOpTypeSampler = 26;
constexpr std::uint16_t kOpTypeSampledImage = 27;
constexpr std::uint16_t kOpTypeArray = 28;
constexpr std::uint16_t kOpTypeRuntimeArray = 29;
constexpr std::uint16_t kOpTypeStruct = 30;
constexpr std::uint16_t kOpTypeOpaque = 31;
constexpr std::uint16_t kOpTypePointer = 32;
constexpr std::uint16_t kOpTypeFunction = 33;
constexpr std::uint16_t kOpTypeEvent = 34;
constexpr std::uint16_t kOpTypeDeviceEvent = 35;
constexpr std::uint16_t kOpTypeReserveId = 36;
constexpr std::uint16_t kOpTypeQueue = 37;
constexpr std::uint16_t kOpTypePipe = 38;
constexpr std::uint16_t kOpTypeForwardPointer = 39;

constexpr std::uint16_t kOpConstantTrue = 41;
constexpr std::uint16_t kOpConstantFalse = 42;
constexpr std::uint16_t kOpConstant = 43;
constexpr std::uint16_t kOpConstantComposite = 44;
constexpr std::uint16_t kOpSpecConstant = 50;
constexpr std::uint16_t kOpSpecConstantComposite = 51;
constexpr std::uint16_t kOpSpecConstantOp = 54;

constexpr std::uint16_t kOpFunction = 55;
constexpr std::uint16_t kOpFunctionParameter = 56;
constexpr std::uint16_t kOpFunctionEnd = 57;
constexpr std::uint16_t kOpVariable = 59;
constexpr std::uint16_t kOpLoad = 61;
constexpr std::uint16_t kOpStore = 62;
constexpr std::uint16_t kOpAccessChain = 65;
constexpr std::uint16_t kOpInBoundsAccessChain = 66;
constexpr std::uint16_t kOpPtrAccessChain = 67;
constexpr std::uint16_t kOpInBoundsPtrAccessChain = 70;
constexpr std::uint16_t kOpDecorate = 71;
constexpr std::uint16_t kOpMemberDecorate = 72;
constexpr std::uint16_t kOpDecorationGroup = 73;
constexpr std::uint16_t kOpGroupDecorate = 74;
constexpr std::uint16_t kOpGroupMemberDecorate = 75;

constexpr std::uint16_t kOpSelectionMerge = 247;
constexpr std::uint16_t kOpLoopMerge = 246;
constexpr std::uint16_t kOpLabel = 248;
constexpr std::uint16_t kOpBranch = 249;
constexpr std::uint16_t kOpBranchConditional = 250;
constexpr std::uint16_t kOpSwitch = 251;
constexpr std::uint16_t kOpKill = 252;
constexpr std::uint16_t kOpReturn = 253;
constexpr std::uint16_t kOpReturnValue = 254;
constexpr std::uint16_t kOpUnreachable = 255;
constexpr std::uint16_t kOpLifetimeStart = 256;
constexpr std::uint16_t kOpLifetimeStop = 257;

enum ResultMode : std::uint8_t {
    RM_NONE = 0,   // no result id
    RM_ID1 = 1,    // defining id is instruction word 1 (types, OpLabel, ...)
    RM_RT2 = 2,    // word 1 = result type id, word 2 = result id
};

enum SectionRank : std::uint8_t {
    SEC_FLOAT = 0,      // debug/nop/line: may appear anywhere
    SEC_CAP = 1,
    SEC_EXT = 2,
    SEC_EXTIMP = 3,
    SEC_MEMMODEL = 4,
    SEC_ENTRY = 5,
    SEC_EXECMODE = 6,
    SEC_ANNOT = 7,
    SEC_TYPECONST = 8,
    SEC_FUNC = 9,
};

// Layout token grammar for operand words after the result slots:
//   'd' required ID word
//   'n' required 32-bit literal word
//   's' SPIR-V packed string operand (variable word count)
//   'a' all remaining words are ID operands
//   'p' OpSwitch-style repeated (literal case, target id) pairs
//   'g' OpGroupMemberDecorate-style repeated (group target id, member literal)
//   't' literal blob to end of instruction (constant value)
//   'm' mixed/opaque tail, do not scan
//   'D' optional ID word
//   'N' optional literal word
//   'r' rest of instruction is a packed string
struct OpInfo {
    std::uint16_t op;
    const char* name;
    std::uint8_t section;
    std::uint8_t result;
    const char* layout;
};

const OpInfo kOpTable[] = {
    {0,   "OpNop",                  SEC_FLOAT,     RM_NONE,  ""},
    {1,   "OpUndef",                SEC_TYPECONST, RM_RT2,   ""},
    {2,   "OpSourceContinued",      SEC_FLOAT,     RM_NONE,  "s"},
    {3,   "OpSource",               SEC_FLOAT,     RM_NONE,  "nnm"},
    {4,   "OpSourceExtension",      SEC_FLOAT,     RM_NONE,  "s"},
    {5,   "OpName",                 SEC_FLOAT,     RM_NONE,  "ds"},
    {6,   "OpMemberName",           SEC_FLOAT,     RM_NONE,  "dns"},
    {7,   "OpString",               SEC_FLOAT,     RM_ID1,   "s"},
    {8,   "OpLine",                 SEC_FLOAT,     RM_NONE,  "dnn"},
    {10,  "OpExtension",            SEC_EXT,       RM_NONE,  "s"},
    {11,  "OpExtInstImport",        SEC_EXTIMP,    RM_ID1,   "s"},
    {12,  "OpExtInst",              SEC_FUNC,      RM_RT2,   "dnm"},
    {14,  "OpMemoryModel",          SEC_MEMMODEL,  RM_NONE,  "nn"},
    {15,  "OpEntryPoint",           SEC_ENTRY,     RM_NONE,  "ndsa"},
    {16,  "OpExecutionMode",        SEC_EXECMODE,  RM_NONE,  "dnm"},
    {17,  "OpCapability",           SEC_CAP,       RM_NONE,  "n"},

    {19,  "OpTypeVoid",             SEC_TYPECONST, RM_ID1,   ""},
    {20,  "OpTypeBool",             SEC_TYPECONST, RM_ID1,   ""},
    {21,  "OpTypeInt",              SEC_TYPECONST, RM_ID1,   "nn"},
    {22,  "OpTypeFloat",            SEC_TYPECONST, RM_ID1,   "n"},
    {23,  "OpTypeVector",           SEC_TYPECONST, RM_ID1,   "dn"},
    {24,  "OpTypeMatrix",           SEC_TYPECONST, RM_ID1,   "dn"},
    {25,  "OpTypeImage",            SEC_TYPECONST, RM_ID1,   "dnnnnnnm"},
    {26,  "OpTypeSampler",          SEC_TYPECONST, RM_ID1,   ""},
    {27,  "OpTypeSampledImage",     SEC_TYPECONST, RM_ID1,   "d"},
    {28,  "OpTypeArray",            SEC_TYPECONST, RM_ID1,   "dd"},
    {29,  "OpTypeRuntimeArray",     SEC_TYPECONST, RM_ID1,   "d"},
    {30,  "OpTypeStruct",           SEC_TYPECONST, RM_ID1,   "a"},
    {31,  "OpTypeOpaque",           SEC_TYPECONST, RM_ID1,   "s"},
    {32,  "OpTypePointer",          SEC_TYPECONST, RM_ID1,   "nd"},
    {33,  "OpTypeFunction",         SEC_TYPECONST, RM_ID1,   "a"},
    {34,  "OpTypeEvent",            SEC_TYPECONST, RM_ID1,   ""},
    {35,  "OpTypeDeviceEvent",      SEC_TYPECONST, RM_ID1,   ""},
    {36,  "OpTypeReserveId",        SEC_TYPECONST, RM_ID1,   ""},
    {37,  "OpTypeQueue",            SEC_TYPECONST, RM_ID1,   ""},
    {38,  "OpTypePipe",             SEC_TYPECONST, RM_ID1,   "n"},
    {39,  "OpTypeForwardPointer",   SEC_TYPECONST, RM_NONE,  "dn"},

    {41,  "OpConstantTrue",        SEC_TYPECONST, RM_RT2,   ""},
    {42,  "OpConstantFalse",        SEC_TYPECONST, RM_RT2,   ""},
    {43,  "OpConstant",             SEC_TYPECONST, RM_RT2,   "t"},
    {44,  "OpConstantComposite",    SEC_TYPECONST, RM_RT2,   "a"},
    {45,  "OpConstantSampler",     SEC_TYPECONST, RM_RT2,   "m"},
    {46,  "OpConstantNull",         SEC_TYPECONST, RM_RT2,   ""},
    {48,  "OpSpecConstantTrue",    SEC_TYPECONST, RM_RT2,   ""},
    {49,  "OpSpecConstantFalse",   SEC_TYPECONST, RM_RT2,   ""},
    {50,  "OpSpecConstant",        SEC_TYPECONST, RM_RT2,   "t"},
    {51,  "OpSpecConstantComposite",SEC_TYPECONST, RM_RT2,   "a"},
    {52,  "OpSpecConstantSampler", SEC_TYPECONST, RM_RT2,   "m"},
    {53,  "OpSpecConstantNull",    SEC_TYPECONST, RM_RT2,   ""},
    {54,  "OpSpecConstantOp",       SEC_TYPECONST, RM_RT2,   "nm"},

    {55,  "OpFunction",             SEC_FUNC,      RM_RT2,   "nd"},
    {56,  "OpFunctionParameter",    SEC_FUNC,      RM_RT2,   ""},
    {57,  "OpFunctionEnd",         SEC_FUNC,      RM_NONE,  ""},
    {59,  "OpVariable",             SEC_TYPECONST, RM_RT2,   "nD"},
    {60,  "OpImageTexelPointer",    SEC_FUNC,      RM_RT2,   "dd"},
    {61,  "OpLoad",                 SEC_FUNC,      RM_RT2,   "dm"},
    {62,  "OpStore",                SEC_FUNC,      RM_NONE,  "ddm"},
    {63,  "OpCopyMemory",           SEC_FUNC,      RM_NONE,  "ddm"},
    {64,  "OpCopyMemorySized",      SEC_FUNC,      RM_NONE,  "dddm"},
    {65,  "OpAccessChain",          SEC_FUNC,      RM_RT2,   "da"},
    {66,  "OpInBoundsAccessChain",  SEC_FUNC,      RM_RT2,   "da"},
    {67,  "OpPtrAccessChain",      SEC_FUNC,      RM_RT2,   "dda"},
    {68,  "OpArrayLength",          SEC_FUNC,      RM_RT2,   "dn"},
    {69,  "OpGenericPtrMemSemantics", SEC_FUNC,    RM_RT2,   "d"},
    {70,  "OpInBoundsPtrAccessChain", SEC_FUNC,    RM_RT2,   "dda"},
    {71,  "OpDecorate",             SEC_ANNOT,     RM_NONE,  "dnm"},
    {72,  "OpMemberDecorate",      SEC_ANNOT,     RM_NONE,  "dnnm"},
    {73,  "OpDecorationGroup",      SEC_ANNOT,     RM_ID1,   ""},
    {74,  "OpGroupDecorate",       SEC_ANNOT,     RM_NONE,  "a"},
    {75,  "OpGroupMemberDecorate",  SEC_ANNOT,     RM_NONE,  "dg"},

    {77,  "OpVectorExtractDynamic", SEC_FUNC,     RM_RT2,   "dd"},
    {78,  "OpVectorInsertDynamic",  SEC_FUNC,      RM_RT2,   "ddd"},
    {79,  "OpVectorShuffle",        SEC_FUNC,      RM_RT2,   "ddm"},
    {80,  "OpCompositeConstruct",   SEC_FUNC,      RM_RT2,   "a"},
    {81,  "OpCompositeExtract",     SEC_FUNC,      RM_RT2,   "dm"},
    {82,  "OpCompositeInsert",      SEC_FUNC,      RM_RT2,   "ddm"},
    {83,  "OpCopyObject",           SEC_FUNC,      RM_RT2,   "d"},
    {84,  "OpTranspose",            SEC_FUNC,      RM_RT2,   "d"},

    {246, "OpLoopMerge",            SEC_FUNC,      RM_NONE,  "ddnm"},
    {247, "OpSelectionMerge",      SEC_FUNC,      RM_NONE,  "dn"},
    {248, "OpLabel",               SEC_FUNC,      RM_ID1,   ""},
    {249, "OpBranch",               SEC_FUNC,      RM_NONE,  "d"},
    {250, "OpBranchConditional",   SEC_FUNC,      RM_NONE,  "dddm"},
    {251, "OpSwitch",               SEC_FUNC,      RM_NONE,  "ddp"},
    {252, "OpKill",                 SEC_FUNC,      RM_NONE,  ""},
    {253, "OpReturn",               SEC_FUNC,      RM_NONE,  ""},
    {254, "OpReturnValue",          SEC_FUNC,      RM_NONE,  "d"},
    {255, "OpUnreachable",          SEC_FUNC,      RM_NONE,  ""},
    {256, "OpLifetimeStart",        SEC_FUNC,      RM_NONE,  "d"},
    {257, "OpLifetimeStop",         SEC_FUNC,      RM_NONE,  "d"},
};

const OpInfo kDefaultOpInfo = {0, "OpUnknown", SEC_FLOAT, RM_NONE, ""};

const OpInfo& lookupOp(std::uint16_t op) {
    static const std::unordered_map<std::uint32_t, const OpInfo*> table = [] {
        std::unordered_map<std::uint32_t, const OpInfo*> map;
        map.reserve(sizeof(kOpTable) / sizeof(kOpTable[0]) * 2);
        for (const OpInfo& info : kOpTable) map.emplace(info.op, &info);
        return map;
    }();
    auto it = table.find(op);
    return it == table.end() ? kDefaultOpInfo : *it->second;
}

std::string opName(std::uint16_t op) {
    const OpInfo& info = lookupOp(op);
    if (info.op == op) return info.name;
    return "Op#" + std::to_string(op);
}

bool isTerminator(std::uint16_t op) {
    return op == kOpBranch || op == kOpBranchConditional || op == kOpSwitch ||
           op == kOpKill || op == kOpReturn || op == kOpReturnValue ||
           op == kOpUnreachable;
}

std::uint32_t byteswap32(std::uint32_t value) {
    return ((value & 0x000000FFu) << 24) | ((value & 0x0000FF00u) << 8) |
           ((value & 0x00FF0000u) >> 8) | ((value & 0xFF000000u) >> 24);
}

struct Insn {
    std::uint32_t off; // word offset of the header word in the module
    std::uint32_t ord; // ordinal among all instruction headers (including bad)
    std::uint16_t op;
    std::uint32_t wc;
};

struct TypeInfo {
    std::uint16_t opcode = 0;
    std::uint32_t id = 0;
    std::uint32_t off = 0;
    std::uint32_t ord = 0;
    std::uint32_t width = 0;     // integer/float width, vector count, matrix cols
    std::uint32_t signedness = 0;
    std::uint32_t count = 0;      // vector component count / matrix column count
    std::uint32_t elem = 0;      // element/component type id
    std::uint32_t pointee = 0;   // OpTypePointer pointee type id
    std::uint32_t length_id = 0; // OpTypeArray length constant id
    std::vector<std::uint32_t> members;
};

struct ConstInfo {
    std::int64_t value = 0;
    bool known = false;
};

struct IdRef {
    std::uint32_t id;
    std::uint32_t off;
    std::uint32_t ord;
    std::uint16_t op;
};

struct BlockInfo {
    std::uint32_t label_id = 0;
    std::size_t label_insn = 0;
    int func_index = -1;
    int layout_index = -1;
    std::vector<std::size_t> insns; // indices into Auditor::insns_
    std::size_t merge_idx = kNoIndex;
    std::uint16_t merge_op = 0;
    std::uint32_t merge_target = 0;
    std::uint32_t continue_target = 0;
    std::size_t term_idx = kNoIndex;
    std::uint16_t term_op = 0;
    std::vector<std::uint32_t> succ;
    bool reachable = false;
};

struct FuncInfo {
    std::uint32_t id = 0;
    std::size_t func_insn = 0;
    std::vector<std::uint32_t> blocks; // BlockInfo indices in layout order
    std::uint32_t entry_block = kNoIndex;
};

class Auditor {
public:
    Auditor(const AuditOptions& options) : options_(options) {}

    Report run(const std::uint32_t* words, std::size_t word_count) {
        Report report;
        report_ = &report;
        if (word_count == 0 || words == nullptr) {
            add(IssueCode::InputEmpty, 0, kNoIndex, "", "empty SPIR-V input");
            return finish();
        }

        module_.assign(words, words + word_count);
        if (module_.size() < kHeaderWords) {
            add(IssueCode::StreamTooShortForHeader, 0, kNoIndex, "",
                "SPIR-V header requires 5 words but stream has " +
                    std::to_string(module_.size()));
            return finish();
        }

        report.magic = module_[0];
        report.version = module_[1];
        report.generator = module_[2];
        report.bound = module_[3];
        report.schema = module_[4];

        if (module_[0] == kByteSwappedMagic) {
            for (std::uint32_t& word : module_) word = byteswap32(word);
            report.byte_swapped = true;
            report.magic = module_[0];
            report.version = module_[1];
            report.generator = module_[2];
            report.bound = module_[3];
            report.schema = module_[4];
        } else if (module_[0] != kMagicNumber) {
            add(IssueCode::BadMagic, 0, kNoIndex, "",
                "magic word 0x" + hex(module_[0]) +
                    " is neither 0x07230203 nor its byte-swapped form");
            return finish();
        }

        checkHeaderVersion();
        if (report.schema != 0) {
            add(IssueCode::BadSchema, 0, kNoIndex, "",
                "header schema word must be 0, got " + std::to_string(report.schema));
        }

        if (report.bound == 0) {
            add(IssueCode::BoundInvalid, 0, kNoIndex, "",
                "header ID bound is zero");
            return finish();
        }
        if (report.bound > options_.max_id_bound) {
            add(IssueCode::BoundTooLarge, 0, kNoIndex, "",
                "header bound " + std::to_string(report.bound) +
                    " exceeds policy maximum " +
                    std::to_string(options_.max_id_bound));
            return finish();
        }

        bound_ = report.bound;
        defined_.assign(bound_, 0);
        id_type_.assign(bound_, 0);

        parseInstructions();
        resolveUndefinedReferences();
        detectTypeCycles();
        buildControlFlow();
        checkAccessChains();

        return finish();
    }

private:
    AuditOptions options_;
    Report* report_ = nullptr;
    std::vector<std::uint32_t> module_;
    std::vector<Insn> insns_;
    std::vector<unsigned char> defined_;   // indexed by id (<= bound)
    std::vector<std::uint32_t> id_type_;   // result id -> result type id
    std::unordered_map<std::uint32_t, TypeInfo> types_;
    std::unordered_map<std::uint32_t, ConstInfo> constants_;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> type_edges_;
    std::vector<IdRef> refs_;
    std::vector<BlockInfo> blocks_;
    std::vector<FuncInfo> funcs_;
    std::unordered_map<std::uint32_t, std::uint32_t> label_to_block_;
    std::uint32_t bound_ = 0;
    std::uint32_t instruction_count_ = 0;

    static std::string hex(std::uint32_t value) {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%08x", value);
        return std::string(buffer);
    }

    void add(IssueCode code, std::uint32_t offset, std::uint32_t ordinal,
             const std::string& opcode, const std::string& detail) {
        if (report_->issues.size() >= options_.max_issues) return;
        Issue issue;
        issue.code = code;
        issue.word_offset = offset;
        issue.instruction_index = ordinal;
        issue.opcode = opcode;
        issue.detail = detail;
        report_->issues.push_back(std::move(issue));
    }

    Report finish() {
        report_->instruction_count = instruction_count_;
        report_->accepted = report_->issues.empty();
        return std::move(*report_);
    }

    std::uint32_t wordAt(const Insn& in, std::uint32_t index) const {
        if (index >= in.wc) return 0;
        return module_[static_cast<std::size_t>(in.off) + index];
    }

    void checkHeaderVersion() {
        std::uint32_t version = report_->version;
        std::uint32_t major = (version >> 16) & 0xFFu;
        std::uint32_t minor = (version >> 8) & 0xFFu;
        std::uint32_t reserved = (version >> 24) & 0xFFu;
        bool supported = reserved == 0 && major == options_.max_supported_major &&
                         minor <= options_.max_supported_minor;
        if (!supported) {
            add(IssueCode::UnsupportedVersion, 1, kNoIndex, "",
                "unsupported SPIR-V version word 0x" + hex(version) + " (" +
                    std::to_string(major) + "." + std::to_string(minor) +
                    "); host accepts " +
                    std::to_string(options_.max_supported_major) + ".0.." +
                    std::to_string(options_.max_supported_major) + "." +
                    std::to_string(options_.max_supported_minor));
        }
    }

    // ------------------------------------------------------------------
    // Phase 1: framing walk, result registration, type/constant harvest,
    // and syntactic ID operand checks.
    // ------------------------------------------------------------------
    void parseInstructions() {
        std::uint32_t offset = kHeaderWords;
        int function_depth = 0;
        std::uint32_t last_section_rank = 0;

        while (offset < module_.size()) {
            std::uint32_t header_word = module_[offset];
            std::uint32_t wc = header_word >> 16;
            std::uint16_t op = static_cast<std::uint16_t>(header_word & 0xFFFFu);
            std::uint32_t ordinal = instruction_count_++;
            const std::string name = opName(op);

            if (wc == 0) {
                add(IssueCode::WordCountZero, offset, ordinal, name,
                    "instruction header has wordCount 0 (opcode " +
                        std::to_string(op) + ")");
                offset += 1;
                continue;
            }
            if (static_cast<std::size_t>(offset) + wc > module_.size()) {
                add(IssueCode::InstructionTruncated, offset, ordinal, name,
                    "instruction declares " + std::to_string(wc) +
                        " words but only " +
                        std::to_string(module_.size() - offset) +
                        " words remain in the stream");
                break;
            }

            Insn insn{offset, ordinal, op, wc};
            insns_.push_back(insn);
            const OpInfo& info = lookupOp(op);

            bool inside_function_body = function_depth > 0;
            if (!inside_function_body) {
                checkSectionOrder(info, last_section_rank, offset, ordinal, name);
            }
            if (op == kOpFunction) {
                ++function_depth;
            } else if (op == kOpFunctionEnd && function_depth > 0) {
                --function_depth;
            }

            registerResult(insn, info);
            harvestTypeOrConstant(insn);
            scanInstructionIds(insn, info);

            offset += wc;
        }
    }

    void checkSectionOrder(const OpInfo& info, std::uint32_t& last_rank,
                           std::uint32_t offset, std::uint32_t ordinal,
                           const std::string& name) {
        if (info.section < SEC_CAP || info.section > SEC_FUNC) return;
        if (info.section < last_rank) {
            add(IssueCode::SectionOrderViolation, offset, ordinal, name,
                "section rank " + std::to_string(info.section) +
                    " appears after rank " + std::to_string(last_rank) +
                    " (logical SPIR-V section order violated)");
        }
        last_rank = info.section;
    }

    void registerResult(const Insn& in, const OpInfo& info) {
        std::uint32_t result_id = 0;
        std::uint32_t result_type = 0;
        if (info.result == RM_ID1) {
            result_id = wordAt(in, 1);
        } else if (info.result == RM_RT2) {
            result_type = wordAt(in, 1);
            result_id = wordAt(in, 2);
        } else {
            return;
        }
        if (result_id == 0) {
            add(IssueCode::IdZero, in.off, in.ord, opName(in.op),
                "result id of " + opName(in.op) + " is zero");
            return;
        }
        if (result_id >= bound_) {
            add(IssueCode::ResultIdOutOfBound, in.off, in.ord, opName(in.op),
                "result id " + std::to_string(result_id) + " of " +
                    opName(in.op) + " is not < header bound " +
                    std::to_string(bound_));
            return;
        }
        if (defined_[result_id]) {
            add(IssueCode::DuplicateResultId, in.off, in.ord, opName(in.op),
                "result id " + std::to_string(result_id) +
                    " is defined more than once");
            return;
        }
        defined_[result_id] = 1;
        if (info.result == RM_RT2 && result_type != 0 && result_type < bound_) {
            id_type_[result_id] = result_type;
        }
    }

    void harvestTypeOrConstant(const Insn& in) {
        const OpInfo& info = lookupOp(in.op);
        if (info.result == RM_ID1 && in.op >= kOpTypeVoid &&
            in.op <= kOpTypePipe) {
            TypeInfo type;
            type.opcode = in.op;
            type.id = wordAt(in, 1);
            type.off = in.off;
            type.ord = in.ord;
            switch (in.op) {
                case kOpTypeInt:
                    type.width = wordAt(in, 2);
                    type.signedness = wordAt(in, 3);
                    break;
                case kOpTypeFloat:
                    type.width = wordAt(in, 2);
                    break;
                case kOpTypeVector:
                case kOpTypeMatrix:
                    type.elem = wordAt(in, 2);
                    type.count = wordAt(in, 3);
                    type.width = type.count;
                    break;
                case kOpTypeArray:
                    type.elem = wordAt(in, 2);
                    type.length_id = wordAt(in, 3);
                    break;
                case kOpTypeRuntimeArray:
                case kOpTypeSampledImage:
                    type.elem = wordAt(in, 2);
                    break;
                case kOpTypePointer:
                    type.pointee = wordAt(in, 3);
                    break;
                case kOpTypeStruct:
                case kOpTypeFunction:
                    for (std::uint32_t p = 2; p < in.wc; ++p) {
                        type.members.push_back(wordAt(in, p));
                    }
                    break;
                default:
                    break;
            }
            if (type.id != 0 && type.id < bound_) types_[type.id] = type;

            // Dependency graph restricted to the struct/pointer family that
            // can encode recursive type definitions.
            if (in.op == kOpTypeStruct) {
                for (std::uint32_t member : type.members) addTypeEdge(type.id, member);
            } else if (in.op == kOpTypePointer) {
                addTypeEdge(type.id, type.pointee);
            }
        }

        if (in.op == kOpConstant || in.op == kOpSpecConstant) {
            ConstInfo value = readScalarConstant(in);
            std::uint32_t result_id = wordAt(in, 2);
            if (result_id != 0 && result_id < bound_) constants_[result_id] = value;
        } else if (in.op == kOpConstantTrue) {
            std::uint32_t result_id = wordAt(in, 2);
            if (result_id != 0 && result_id < bound_)
                constants_[result_id] = ConstInfo{1, true};
        } else if (in.op == kOpConstantFalse) {
            std::uint32_t result_id = wordAt(in, 2);
            if (result_id != 0 && result_id < bound_)
                constants_[result_id] = ConstInfo{0, true};
        }
    }

    void addTypeEdge(std::uint32_t from, std::uint32_t to) {
        type_edges_[from].push_back(to);
        type_edges_[to]; // ensure target node exists for cycle traversal
    }

    ConstInfo readScalarConstant(const Insn& in) const {
        ConstInfo result;
        std::uint32_t type_id = wordAt(in, 1);
        std::uint32_t width = 32;
        bool signed_integer = false;
        auto type_it = types_.find(type_id);
        if (type_it != types_.end()) {
            width = type_it->second.width ? type_it->second.width : 32;
            signed_integer = type_it->second.opcode == kOpTypeInt &&
                             type_it->second.signedness == 1;
        }
        if (width <= 32) {
            std::uint32_t raw = wordAt(in, 3);
            if (signed_integer && width < 32 && width > 0) {
                std::uint32_t mask = (1u << width) - 1u;
                raw &= mask;
                if (raw & (1u << (width - 1))) {
                    result.value = static_cast<std::int64_t>(raw) -
                                   static_cast<std::int64_t>(1ull << width);
                } else {
                    result.value = static_cast<std::int64_t>(raw);
                }
            } else if (signed_integer) {
                result.value = static_cast<std::int64_t>(static_cast<std::int32_t>(raw));
            } else {
                result.value = static_cast<std::int64_t>(raw);
            }
        } else {
            std::uint64_t low = wordAt(in, 3);
            std::uint64_t high = wordAt(in, 4);
            std::uint64_t raw64 = low | (high << 32);
            result.value = signed_integer
                               ? static_cast<std::int64_t>(raw64)
                               : static_cast<std::int64_t>(raw64);
        }
        result.known = true;
        return result;
    }

    // ------------------------------------------------------------------
    // ID operand walking / legality
    // ------------------------------------------------------------------
    void scanInstructionIds(const Insn& in, const OpInfo& info) {
        if (info.result == RM_RT2) checkIdWord(in, 1); // result type
        std::uint32_t start = 1;
        if (info.result == RM_ID1) start = 2;
        if (info.result == RM_RT2) start = 3;
        walkLayout(in, info.layout, start);
    }

    void walkLayout(const Insn& in, const char* layout, std::uint32_t pos) {
        if (layout == nullptr) return;
        for (const char* token = layout; *token != '\0'; ++token) {
            switch (*token) {
                case 'd':
                    if (pos < in.wc) { checkIdWord(in, pos); ++pos; }
                    break;
                case 'D':
                    if (pos < in.wc) { checkIdWord(in, pos); ++pos; }
                    break;
                case 'n':
                    if (pos < in.wc) ++pos;
                    break;
                case 'N':
                    if (pos < in.wc) ++pos;
                    break;
                case 's':
                    pos = skipString(in, pos);
                    break;
                case 'r':
                    pos = skipString(in, pos);
                    break;
                case 'a':
                    while (pos < in.wc) { checkIdWord(in, pos); ++pos; }
                    break;
                case 'p': // (literal, target id) pairs
                    while (pos + 1 < in.wc) {
                        checkIdWord(in, pos + 1);
                        pos += 2;
                    }
                    break;
                case 'g': // (group id, member literal) pairs after first group id
                    while (pos + 1 < in.wc) {
                        checkIdWord(in, pos);
                        pos += 2;
                    }
                    break;
                case 't':
                case 'm':
                    pos = in.wc;
                    break;
                default:
                    pos = in.wc;
                    break;
            }
            if (pos > in.wc) pos = in.wc;
        }
    }

    std::uint32_t skipString(const Insn& in, std::uint32_t pos) const {
        if (pos >= in.wc) return pos;
        for (std::uint32_t word_index = pos; word_index < in.wc; ++word_index) {
            std::uint32_t word =
                module_[static_cast<std::size_t>(in.off) + word_index];
            for (std::uint32_t byte = 0; byte < 4; ++byte) {
                if (((word >> (8 * byte)) & 0xFFu) == 0) {
                    std::uint32_t nul_byte = word_index * 4 + byte;
                    return (nul_byte + 4) / 4; // next word after padded NUL
                }
            }
        }
        return in.wc; // unterminated string: consume the rest
    }

    void checkIdWord(const Insn& in, std::uint32_t word_index) {
        std::uint32_t id = wordAt(in, word_index);
        refs_.push_back(IdRef{id, in.off, in.ord, in.op});
        if (id == 0) {
            add(IssueCode::IdZero, in.off, in.ord, opName(in.op),
                "ID operand at instruction word " +
                    std::to_string(word_index) + " of " + opName(in.op) +
                    " is zero");
            return;
        }
        if (id >= bound_) {
            add(IssueCode::OperandIdOutOfBound, in.off, in.ord, opName(in.op),
                "ID operand " + std::to_string(id) + " at word " +
                    std::to_string(word_index) + " of " + opName(in.op) +
                    " is not < header bound " + std::to_string(bound_));
        }
    }

    void resolveUndefinedReferences() {
        for (const IdRef& ref : refs_) {
            if (ref.id == 0 || ref.id >= bound_) continue; // already diagnosed
            if (!defined_[ref.id]) {
                add(IssueCode::UndefinedIdReference, ref.off, ref.ord,
                    opName(ref.op),
                    "ID " + std::to_string(ref.id) + " referenced by " +
                        opName(ref.op) + " is never defined by a result id");
            }
        }
    }

    // ------------------------------------------------------------------
    // Type dependency graph cycle detection (iterative DFS, no recursion).
    // ------------------------------------------------------------------
    void detectTypeCycles() {
        enum Color : std::uint8_t { WHITE = 0, GRAY = 1, BLACK = 2 };
        std::unordered_map<std::uint32_t, std::uint8_t> color;
        color.reserve(type_edges_.size() * 2 + 1);
        for (const auto& node : type_edges_) {
            color.emplace(node.first, WHITE);
            for (std::uint32_t target : node.second) color.emplace(target, WHITE);
        }

        for (const auto& root_entry : type_edges_) {
            std::uint32_t root = root_entry.first;
            if (color[root] != WHITE) continue;

            std::vector<std::pair<std::uint32_t, std::size_t>> stack;
            color[root] = GRAY;
            stack.emplace_back(root, 0);

            while (!stack.empty()) {
                std::uint32_t node = stack.back().first;
                auto edges_it = type_edges_.find(node);
                const std::vector<std::uint32_t>* edges =
                    edges_it == type_edges_.end() ? nullptr : &edges_it->second;

                if (edges != nullptr && stack.back().second < edges->size()) {
                    std::uint32_t next = (*edges)[stack.back().second++];
                    std::uint8_t next_color = color[next];
                    if (next_color == WHITE) {
                        color[next] = GRAY;
                        stack.emplace_back(next, 0);
                    } else if (next_color == GRAY) {
                        reportCycle(stack, next);
                    }
                } else {
                    color[node] = BLACK;
                    stack.pop_back();
                }
            }
        }
    }

    void reportCycle(const std::vector<std::pair<std::uint32_t, std::size_t>>& stack,
                     std::uint32_t closing_id) {
        std::size_t start = 0;
        for (std::size_t i = 0; i < stack.size(); ++i) {
            if (stack[i].first == closing_id) { start = i; break; }
        }
        std::string path;
        for (std::size_t i = start; i < stack.size(); ++i) {
            if (!path.empty()) path += " -> ";
            path += "%" + std::to_string(stack[i].first);
        }
        path += " -> %" + std::to_string(closing_id);

        std::uint32_t offset = 0;
        std::uint32_t ordinal = kNoIndex;
        auto type_it = types_.find(closing_id);
        if (type_it != types_.end()) {
            offset = type_it->second.off;
            ordinal = type_it->second.ord;
        }
        add(IssueCode::RecursiveTypeCycle, offset, ordinal, "OpTypeStruct/OpTypePointer",
            "recursive type dependency cycle: " + path +
                "; recursive type graphs are rejected by the admission policy");
    }

    // ------------------------------------------------------------------
    // Control-flow construction and structured-flow checks.
    // ------------------------------------------------------------------
    void buildControlFlow() {
        int current_func = -1;
        std::size_t current_block = kNoIndex;

        for (std::size_t insn_index = 0; insn_index < insns_.size(); ++insn_index) {
            const Insn& in = insns_[insn_index];

            if (in.op == kOpFunction) {
                FuncInfo func;
                func.id = wordAt(in, 2);
                func.func_insn = insn_index;
                funcs_.push_back(std::move(func));
                current_func = static_cast<int>(funcs_.size()) - 1;
                current_block = kNoIndex;
                continue;
            }
            if (in.op == kOpFunctionEnd) {
                current_func = -1;
                current_block = kNoIndex;
                continue;
            }
            if (in.op == kOpLabel) {
                if (current_func < 0) {
                    add(IssueCode::LabelOutsideFunction, in.off, in.ord, "OpLabel",
                        "OpLabel block %" + std::to_string(wordAt(in, 1)) +
                            " appears outside any OpFunction/OpFunctionEnd body");
                }
                BlockInfo block;
                block.label_id = wordAt(in, 1);
                block.label_insn = insn_index;
                block.func_index = current_func;
                block.layout_index = current_func >= 0
                                         ? static_cast<int>(funcs_[current_func].blocks.size())
                                         : -1;
                blocks_.push_back(std::move(block));
                std::uint32_t block_index = static_cast<std::uint32_t>(blocks_.size() - 1);
                label_to_block_[blocks_[block_index].label_id] = block_index;
                if (current_func >= 0) {
                    FuncInfo& func = funcs_[current_func];
                    if (func.entry_block == kNoIndex) func.entry_block = block_index;
                    func.blocks.push_back(block_index);
                }
                current_block = block_index;
            }

            if (current_block != kNoIndex) {
                blocks_[current_block].insns.push_back(insn_index);
            }

            if (in.op == kOpSelectionMerge || in.op == kOpLoopMerge) {
                if (current_block == kNoIndex) {
                    add(IssueCode::MergePlacementInvalid, in.off, in.ord, opName(in.op),
                        "merge directive appears outside of an OpLabel block");
                } else {
                    BlockInfo& block = blocks_[current_block];
                    if (block.merge_op != 0) {
                        add(IssueCode::MergeConflict, in.off, in.ord, opName(in.op),
                            "block %" + std::to_string(block.label_id) +
                                " already carries " + opName(block.merge_op));
                    }
                    block.merge_idx = insn_index;
                    block.merge_op = in.op;
                    block.merge_target = wordAt(in, 1);
                    if (in.op == kOpLoopMerge) block.continue_target = wordAt(in, 2);
                }
            }

            if (isTerminator(in.op) && current_block != kNoIndex) {
                BlockInfo& block = blocks_[current_block];
                block.term_idx = insn_index;
                block.term_op = in.op;
                extractSuccessors(in, block);
            }
        }

        validateBlockStructure();
        validateMergeTargets();
        analyzeReachabilityAndBackEdges();
    }

    void extractSuccessors(const Insn& in, BlockInfo& block) const {
        switch (in.op) {
            case kOpBranch:
                if (in.wc >= 2) block.succ.push_back(wordAt(in, 1));
                break;
            case kOpBranchConditional:
                if (in.wc >= 3) {
                    block.succ.push_back(wordAt(in, 2));
                    block.succ.push_back(wordAt(in, 3));
                }
                break;
            case kOpSwitch:
                if (in.wc >= 3) block.succ.push_back(wordAt(in, 2)); // default
                for (std::uint32_t pos = 3; pos + 1 < in.wc; pos += 2) {
                    block.succ.push_back(wordAt(in, pos + 1)); // target label
                }
                break;
            default:
                break;
        }
    }

    const Insn* insnAt(std::size_t index) const {
        return index < insns_.size() ? &insns_[index] : nullptr;
    }

    void validateBlockStructure() {
        for (BlockInfo& block : blocks_) {
            if (block.insns.empty()) continue;
            const Insn* last = insnAt(block.insns.back());
            if (last != nullptr && !isTerminator(last->op)) {
                add(IssueCode::BlockMissingTerminator, last->off, last->ord,
                    opName(last->op),
                    "block %" + std::to_string(block.label_id) +
                        " ends with " + opName(last->op) +
                        " instead of a branch/return terminator");
            }

            if (block.merge_op == 0 || block.merge_idx == kNoIndex) continue;
            const Insn* merge = insnAt(block.merge_idx);
            if (merge == nullptr) continue;

            bool immediatelyBeforeTerminator =
                block.term_idx != kNoIndex && block.insns.size() >= 2 &&
                block.insns[block.insns.size() - 2] == block.merge_idx &&
                block.insns.back() == block.term_idx;
            bool validTerminator = block.term_op == kOpBranch ||
                                   block.term_op == kOpBranchConditional ||
                                   block.term_op == kOpSwitch;
            if (!immediatelyBeforeTerminator || !validTerminator) {
                add(IssueCode::MergePlacementInvalid, merge->off, merge->ord,
                    opName(merge->op),
                    opName(merge->op) + " in block %" +
                        std::to_string(block.label_id) +
                        " must be the last instruction before a branch/switch "
                        "terminator");
            }
        }
    }

    void validateMergeTargets() {
        for (const BlockInfo& block : blocks_) {
            if (block.merge_op == 0) continue;
            const Insn* merge = insnAt(block.merge_idx);

            validateLabelTarget(block.merge_target, block, merge,
                                IssueCode::MergeTargetNotLabel,
                                "merge block");

            if (block.merge_op == kOpLoopMerge) {
                bool continue_ok = validateLabelTarget(
                    block.continue_target, block, merge,
                    IssueCode::LoopContinueInvalid, "loop continue target");
                if (continue_ok && block.continue_target != block.label_id) {
                    auto cont_it = label_to_block_.find(block.continue_target);
                    if (cont_it != label_to_block_.end()) {
                        const BlockInfo& cont = blocks_[cont_it->second];
                        bool closes_to_header =
                            cont.term_op == kOpBranch &&
                            std::find(cont.succ.begin(), cont.succ.end(),
                                      block.label_id) != cont.succ.end();
                        if (!closes_to_header) {
                            add(IssueCode::LoopContinueNotClosing,
                                merge->off, merge->ord, "OpLoopMerge",
                                "continue block %" +
                                    std::to_string(block.continue_target) +
                                    " must end with OpBranch to loop header %" +
                                    std::to_string(block.label_id));
                        }
                    }
                }
                if (block.continue_target == block.merge_target &&
                    block.continue_target != 0) {
                    add(IssueCode::LoopContinueInvalid, merge->off, merge->ord,
                        "OpLoopMerge",
                        "continue target %" +
                            std::to_string(block.continue_target) +
                            " equals merge target");
                }
            }
        }
    }

    // Returns true when the target resolves to a label in the same function.
    bool validateLabelTarget(std::uint32_t target_id, const BlockInfo& owner,
                             const Insn* merge, IssueCode missing_code,
                             const char* role) {
        if (target_id == 0 || target_id >= bound_) return false; // already reported
        auto it = label_to_block_.find(target_id);
        if (it == label_to_block_.end()) {
            add(missing_code, merge->off, merge->ord, opName(merge->op),
                role + std::string(" id %") + std::to_string(target_id) +
                       " is not the result of an OpLabel instruction");
            return false;
        }
        const BlockInfo& target = blocks_[it->second];
        if (target.func_index != owner.func_index) {
            add(IssueCode::MergeTargetWrongFunction, merge->off, merge->ord,
                opName(merge->op),
                role + std::string(" %") + std::to_string(target_id) +
                       " belongs to a different function than header block %" +
                       std::to_string(owner.label_id));
            return false;
        }
        if (target_id == owner.label_id && missing_code == IssueCode::MergeTargetNotLabel) {
            add(IssueCode::MergeTargetSelf, merge->off, merge->ord,
                opName(merge->op),
                "merge target %" + std::to_string(target_id) +
                    " is the merge/header block itself");
            return false;
        }
        return true;
    }

    void analyzeReachabilityAndBackEdges() {
        // Cross-function branch targets are structural violations.
        for (const BlockInfo& block : blocks_) {
            const Insn* term = insnAt(block.term_idx);
            for (std::uint32_t target : block.succ) {
                if (target == 0 || target >= bound_) continue;
                auto it = label_to_block_.find(target);
                if (it != label_to_block_.end() &&
                    blocks_[it->second].func_index != block.func_index &&
                    term != nullptr) {
                    add(IssueCode::BranchTargetWrongFunction, term->off,
                        term->ord, opName(term->op),
                        "branch in block %" + std::to_string(block.label_id) +
                            " targets label %" + std::to_string(target) +
                            " in another function");
                }
            }
        }

        for (FuncInfo& func : funcs_) {
            if (func.entry_block == kNoIndex) continue;

            // Iterative BFS over the CFG.
            std::vector<std::uint32_t> queue;
            queue.push_back(func.entry_block);
            blocks_[func.entry_block].reachable = true;
            for (std::size_t q = 0; q < queue.size(); ++q) {
                const BlockInfo& block = blocks_[queue[q]];
                for (std::uint32_t target_id : block.succ) {
                    auto it = label_to_block_.find(target_id);
                    if (it == label_to_block_.end()) continue;
                    std::uint32_t target_index = it->second;
                    BlockInfo& target = blocks_[target_index];
                    if (target.func_index != block.func_index) continue;
                    if (!target.reachable) {
                        target.reachable = true;
                        queue.push_back(target_index);
                    }
                }
            }

            for (std::uint32_t block_index : func.blocks) {
                BlockInfo& block = blocks_[block_index];
                if (!block.reachable) {
                    const Insn* label = insnAt(block.label_insn);
                    add(IssueCode::UnreachableBlock,
                        label ? label->off : 0, label ? label->ord : kNoIndex,
                        "OpLabel",
                        "block %" + std::to_string(block.label_id) +
                            " is not reachable from the function entry block");
                }

                const Insn* term = insnAt(block.term_idx);
                for (std::uint32_t target_id : block.succ) {
                    auto it = label_to_block_.find(target_id);
                    if (it == label_to_block_.end()) continue;
                    const BlockInfo& target = blocks_[it->second];
                    if (target.func_index != block.func_index) continue;
                    if (target.layout_index <= block.layout_index) {
                        if (!block.reachable) {
                            add(IssueCode::UnreachableBackEdge,
                                term ? term->off : 0,
                                term ? term->ord : kNoIndex,
                                term ? opName(term->op) : "",
                                "back edge from unreachable block %" +
                                    std::to_string(block.label_id) + " to %" +
                                    std::to_string(target_id));
                        } else if (target.merge_op != kOpLoopMerge) {
                            add(IssueCode::IllegalBackEdge,
                                term ? term->off : 0,
                                term ? term->ord : kNoIndex,
                                term ? opName(term->op) : "",
                                "back edge %" + std::to_string(block.label_id) +
                                    " -> " + std::to_string(target_id) +
                                    " targets a block without OpLoopMerge; "
                                    "structured loop rule violated");
                        }
                    }
                }
            }
        }
    }

    // ------------------------------------------------------------------
    // OpAccessChain constant-index bounds checking.
    // ------------------------------------------------------------------
    void checkAccessChains() {
        for (const Insn& in : insns_) {
            if (in.op != kOpAccessChain && in.op != kOpInBoundsAccessChain &&
                in.op != kOpPtrAccessChain && in.op != kOpInBoundsPtrAccessChain) {
                continue;
            }
            checkOneAccessChain(in);
        }
    }

    void checkOneAccessChain(const Insn& in) {
        std::uint32_t base = wordAt(in, 3);
        std::uint32_t index_start = 4;
        if (in.op == kOpPtrAccessChain || in.op == kOpInBoundsPtrAccessChain) {
            // Word 4 is the pointer-arithmetic Element offset; it does not
            // walk the aggregate type and has no static aggregate bound.
            index_start = 5;
        }

        if (base == 0 || base >= bound_) return; // syntactic issue reported
        std::uint32_t base_pointer_type = id_type_[base];
        if (base_pointer_type == 0) {
            add(IssueCode::AccessChainBadBase, in.off, in.ord, opName(in.op),
                "base id %" + std::to_string(base) +
                    " has no declared result type");
            return;
        }
        auto pointer_it = types_.find(base_pointer_type);
        if (pointer_it == types_.end() ||
            pointer_it->second.opcode != kOpTypePointer) {
            add(IssueCode::AccessChainBadBase, in.off, in.ord, opName(in.op),
                "base type %" + std::to_string(base_pointer_type) +
                    " is not an OpTypePointer");
            return;
        }

        std::uint32_t current_type = pointer_it->second.pointee;

        for (std::uint32_t pos = index_start; pos < in.wc; ++pos) {
            std::uint32_t index_id = wordAt(in, pos);
            if (index_id == 0 || index_id >= bound_) return; // reported

            auto type_it = types_.find(current_type);
            if (type_it == types_.end()) {
                add(IssueCode::AccessChainTypeError, in.off, in.ord,
                    opName(in.op),
                    "chain reaches unknown type id %" +
                        std::to_string(current_type));
                return;
            }
            const TypeInfo& type = type_it->second;
            auto constant_it = constants_.find(index_id);
            bool index_constant = constant_it != constants_.end();
            std::int64_t index_value = index_constant ? constant_it->second.value : 0;

            switch (type.opcode) {
                case kOpTypeStruct: {
                    if (!index_constant) {
                        add(IssueCode::StructIndexNotConstant, in.off, in.ord,
                            opName(in.op),
                            "struct member index %" +
                                std::to_string(index_id) +
                                " must be a constant integer");
                        return;
                    }
                    std::size_t member_count = type.members.size();
                    if (index_value < 0 ||
                        static_cast<std::uint64_t>(index_value) >= member_count) {
                        addAccessOutOfBounds(in, index_value,
                                             static_cast<std::uint64_t>(member_count),
                                             "OpTypeStruct");
                        return;
                    }
                    current_type =
                        type.members[static_cast<std::size_t>(index_value)];
                    break;
                }
                case kOpTypeArray: {
                    std::uint64_t length = 0;
                    bool length_known = false;
                    auto length_it = constants_.find(type.length_id);
                    if (length_it != constants_.end()) {
                        length = static_cast<std::uint64_t>(
                            std::max<std::int64_t>(0, length_it->second.value));
                        length_known = true;
                    }
                    if (index_constant &&
                        (index_value < 0 ||
                         (length_known &&
                          static_cast<std::uint64_t>(index_value) >= length))) {
                        addAccessOutOfBounds(in, index_value, length, "OpTypeArray");
                        return;
                    }
                    current_type = type.elem;
                    break;
                }
                case kOpTypeRuntimeArray:
                    current_type = type.elem; // no static length to check
                    break;
                case kOpTypeVector:
                case kOpTypeMatrix: {
                    std::uint64_t count = type.count;
                    if (index_constant &&
                        (index_value < 0 ||
                         static_cast<std::uint64_t>(index_value) >= count)) {
                        addAccessOutOfBounds(in, index_value, count,
                                             type.opcode == kOpTypeVector
                                                 ? "OpTypeVector"
                                                 : "OpTypeMatrix");
                        return;
                    }
                    current_type = type.elem;
                    break;
                }
                default:
                    add(IssueCode::AccessChainTypeError, in.off, in.ord,
                        opName(in.op),
                        "index applied to " + opName(type.opcode) +
                            " which is not an aggregate supporting indexing");
                    return;
            }
        }
    }

    void addAccessOutOfBounds(const Insn& in, std::int64_t index_value,
                              std::uint64_t bound_value, const char* type_name) {
        add(IssueCode::AccessChainIndexOutOfBounds, in.off, in.ord,
            opName(in.op),
            "access chain index " + std::to_string(index_value) +
                " is outside " + type_name + " bounds [0, " +
                std::to_string(bound_value) + ")");
    }
};

} // namespace

// ----------------------------------------------------------------------
// Public API
// ----------------------------------------------------------------------

bool Report::has(IssueCode code) const {
    return find(code) != nullptr;
}

std::size_t Report::count(IssueCode code) const {
    std::size_t result = 0;
    for (const Issue& issue : issues) {
        if (issue.code == code) ++result;
    }
    return result;
}

const Issue* Report::find(IssueCode code) const {
    for (const Issue& issue : issues) {
        if (issue.code == code) return &issue;
    }
    return nullptr;
}

Report audit_words(const std::uint32_t* words, std::size_t word_count,
                   const AuditOptions& options) {
    try {
        Auditor auditor(options);
        return auditor.run(words, word_count);
    } catch (const std::exception& error) {
        Report report;
        report.accepted = false;
        Issue issue;
        issue.code = IssueCode::InternalError;
        issue.word_offset = 0;
        issue.instruction_index = kNoIndex;
        issue.detail = std::string("checker exception: ") + error.what();
        report.issues.push_back(std::move(issue));
        return report;
    } catch (...) {
        Report report;
        report.accepted = false;
        Issue issue;
        issue.code = IssueCode::InternalError;
        issue.instruction_index = kNoIndex;
        issue.detail = "checker unknown exception";
        report.issues.push_back(std::move(issue));
        return report;
    }
}

Report audit_bytes(const std::uint8_t* data, std::size_t size,
                   const AuditOptions& options) {
    if (data == nullptr || size == 0) {
        return audit_words(nullptr, 0, options);
    }
    std::vector<std::uint32_t> words((size + 3) / 4, 0);
    for (std::size_t i = 0; i < size; ++i) {
        words[i / 4] |= static_cast<std::uint32_t>(data[i]) << (8 * (i % 4));
    }
    Report report = audit_words(words.data(), words.size(), options);
    if (size % 4 != 0) {
        Issue issue;
        issue.code = IssueCode::InputLengthNotWordAligned;
        issue.word_offset = 0;
        issue.instruction_index = kNoIndex;
        issue.detail = "input size " + std::to_string(size) +
                       " bytes is not a multiple of 4";
        report.issues.insert(report.issues.begin(), std::move(issue));
        report.accepted = false;
    }
    return report;
}

Report audit_bytes(const std::vector<std::uint8_t>& bytes,
                   const AuditOptions& options) {
    return audit_bytes(bytes.empty() ? nullptr : bytes.data(), bytes.size(),
                       options);
}

Report audit_file(const std::string& path, const AuditOptions& options) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        Report report;
        report.accepted = false;
        Issue issue;
        issue.code = IssueCode::InternalError;
        issue.instruction_index = kNoIndex;
        issue.detail = "cannot open SPIR-V file: " + path;
        report.issues.push_back(std::move(issue));
        return report;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                    std::istreambuf_iterator<char>());
    return audit_bytes(bytes, options);
}

const char* issue_code_name(IssueCode code) {
    switch (code) {
        case IssueCode::None: return "None";
        case IssueCode::InputEmpty: return "InputEmpty";
        case IssueCode::InputLengthNotWordAligned: return "InputLengthNotWordAligned";
        case IssueCode::StreamTooShortForHeader: return "StreamTooShortForHeader";
        case IssueCode::BadMagic: return "BadMagic";
        case IssueCode::UnsupportedVersion: return "UnsupportedVersion";
        case IssueCode::BadSchema: return "BadSchema";
        case IssueCode::BoundInvalid: return "BoundInvalid";
        case IssueCode::BoundTooLarge: return "BoundTooLarge";
        case IssueCode::InternalError: return "InternalError";
        case IssueCode::WordCountZero: return "WordCountZero";
        case IssueCode::InstructionTruncated: return "InstructionTruncated";
        case IssueCode::IdZero: return "IdZero";
        case IssueCode::ResultIdOutOfBound: return "ResultIdOutOfBound";
        case IssueCode::OperandIdOutOfBound: return "OperandIdOutOfBound";
        case IssueCode::DuplicateResultId: return "DuplicateResultId";
        case IssueCode::UndefinedIdReference: return "UndefinedIdReference";
        case IssueCode::SectionOrderViolation: return "SectionOrderViolation";
        case IssueCode::RecursiveTypeCycle: return "RecursiveTypeCycle";
        case IssueCode::MergeTargetNotLabel: return "MergeTargetNotLabel";
        case IssueCode::MergeTargetWrongFunction: return "MergeTargetWrongFunction";
        case IssueCode::MergeTargetSelf: return "MergeTargetSelf";
        case IssueCode::MergePlacementInvalid: return "MergePlacementInvalid";
        case IssueCode::MergeConflict: return "MergeConflict";
        case IssueCode::LoopContinueInvalid: return "LoopContinueInvalid";
        case IssueCode::LoopContinueNotClosing: return "LoopContinueNotClosing";
        case IssueCode::BlockMissingTerminator: return "BlockMissingTerminator";
        case IssueCode::LabelOutsideFunction: return "LabelOutsideFunction";
        case IssueCode::BranchTargetWrongFunction: return "BranchTargetWrongFunction";
        case IssueCode::UnreachableBlock: return "UnreachableBlock";
        case IssueCode::IllegalBackEdge: return "IllegalBackEdge";
        case IssueCode::UnreachableBackEdge: return "UnreachableBackEdge";
        case IssueCode::AccessChainBadBase: return "AccessChainBadBase";
        case IssueCode::AccessChainTypeError: return "AccessChainTypeError";
        case IssueCode::AccessChainIndexOutOfBounds: return "AccessChainIndexOutOfBounds";
        case IssueCode::StructIndexNotConstant: return "StructIndexNotConstant";
    }
    return "UnknownIssue";
}

std::string version_to_string(std::uint32_t version) {
    std::uint32_t major = (version >> 16) & 0xFFu;
    std::uint32_t minor = (version >> 8) & 0xFFu;
    return std::to_string(major) + "." + std::to_string(minor);
}

} // namespace spirv_audit
