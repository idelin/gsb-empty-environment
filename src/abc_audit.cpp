// Zero-dependency C++17 SWF/ABC static auditor implementation.

#include "swf_abc/abc_audit.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace swf_abc {

using namespace wire;
using namespace wire::op;

// ---------------------------------------------------------------------------
// Issue metadata
// ---------------------------------------------------------------------------

const char* issueName(Issue issue) {
    switch (issue) {
    case Issue::Ok: return "OK";
    case Issue::SwfTooShort: return "SWF_TOO_SHORT";
    case Issue::SwfBadSignature: return "SWF_BAD_SIGNATURE";
    case Issue::SwfCompressed: return "SWF_COMPRESSED";
    case Issue::SwfLengthMismatch: return "SWF_LENGTH_MISMATCH";
    case Issue::RectTruncated: return "RECT_TRUNCATED";
    case Issue::RectInvalid: return "RECT_INVALID";
    case Issue::TagHeaderTruncated: return "TAG_HEADER_TRUNCATED";
    case Issue::TagLongLengthTruncated: return "TAG_LONG_LENGTH_TRUNCATED";
    case Issue::TagBodyTruncated: return "TAG_BODY_TRUNCATED";
    case Issue::TagCountLimit: return "TAG_COUNT_LIMIT";
    case Issue::DoabcFlagsTruncated: return "DOABC_FLAGS_TRUNCATED";
    case Issue::DoabcNameUnterminated: return "DOABC_NAME_UNTERMINATED";
    case Issue::DoabcPayloadEmpty: return "DOABC_PAYLOAD_EMPTY";
    case Issue::AbcHeaderTruncated: return "ABC_HEADER_TRUNCATED";
    case Issue::Leb128TooManyBytes: return "LEB128_TOO_MANY_BYTES";
    case Issue::Leb128Overflow: return "LEB128_OVERFLOW";
    case Issue::Leb128NonCanonical: return "LEB128_NON_CANONICAL";
    case Issue::AbcTruncated: return "ABC_TRUNCATED";
    case Issue::AbcCountLimit: return "ABC_COUNT_LIMIT";
    case Issue::StringTruncated: return "STRING_TRUNCATED";
    case Issue::DoubleTruncated: return "DOUBLE_TRUNCATED";
    case Issue::NamespaceKindInvalid: return "NAMESPACE_KIND_INVALID";
    case Issue::NamespaceRefOutOfRange: return "NAMESPACE_REF_OUT_OF_RANGE";
    case Issue::NsSetTruncated: return "NS_SET_TRUNCATED";
    case Issue::NsSetRefOutOfRange: return "NS_SET_REF_OUT_OF_RANGE";
    case Issue::MultinameKindInvalid: return "MULTINAME_KIND_INVALID";
    case Issue::MultinameRefOutOfRange: return "MULTINAME_REF_OUT_OF_RANGE";
    case Issue::MethodTruncated: return "METHOD_TRUNCATED";
    case Issue::MethodIndexRefOutOfRange: return "METHOD_INDEX_REF_OUT_OF_RANGE";
    case Issue::MetadataTruncated: return "METADATA_TRUNCATED";
    case Issue::InstanceTruncated: return "INSTANCE_TRUNCATED";
    case Issue::ClassTruncated: return "CLASS_TRUNCATED";
    case Issue::ScriptTruncated: return "SCRIPT_TRUNCATED";
    case Issue::BodyTruncated: return "BODY_TRUNCATED";
    case Issue::TraitTruncated: return "TRAIT_TRUNCATED";
    case Issue::TraitKindInvalid: return "TRAIT_KIND_INVALID";
    case Issue::ConstantRefOutOfRange: return "CONSTANT_REF_OUT_OF_RANGE";
    case Issue::SuperChainCycle: return "SUPER_CHAIN_CYCLE";
    case Issue::StringRefOutOfRange: return "STRING_REF_OUT_OF_RANGE";
    case Issue::TraitRefOutOfRange: return "TRAIT_REF_OUT_OF_RANGE";
    case Issue::ExceptionTableTruncated: return "EXCEPTION_TABLE_TRUNCATED";
    case Issue::ExceptionRangeInvalid: return "EXCEPTION_RANGE_INVALID";
    case Issue::ExceptionTargetNotBoundary: return "EXCEPTION_TARGET_NOT_BOUNDARY";
    case Issue::CodeTruncated: return "CODE_TRUNCATED";
    case Issue::OpcodeIllegal: return "OPCODE_ILLEGAL";
    case Issue::InstructionTruncated: return "INSTRUCTION_TRUNCATED";
    case Issue::LookupswitchTruncated: return "LOOKUPSWITCH_TRUNCATED";
    case Issue::BranchTargetOutOfCode: return "BRANCH_TARGET_OUT_OF_CODE";
    case Issue::BranchTargetNotInstructionStart:
        return "BRANCH_TARGET_NOT_INSTRUCTION_START";
    case Issue::StackUnderflow: return "STACK_UNDERFLOW";
    case Issue::StackOverflowMaxStack: return "STACK_OVERFLOW_MAX_STACK";
    case Issue::ScopeUnderflow: return "SCOPE_UNDERFLOW";
    case Issue::ScopeOverflowMaxDepth: return "SCOPE_OVERFLOW_MAX_DEPTH";
    case Issue::LocalSlotOutOfRange: return "LOCAL_SLOT_OUT_OF_RANGE";
    case Issue::InstructionPoolIndexOutOfRange:
        return "INSTRUCTION_POOL_INDEX_OUT_OF_RANGE";
    case Issue::AnalysisStateLimit: return "ANALYSIS_STATE_LIMIT";
    }
    return "UNKNOWN_ISSUE";
}

const char* issueMessage(Issue issue) {
    switch (issue) {
    case Issue::Ok: return "no issue";
    case Issue::SwfTooShort: return "SWF input is shorter than the 8-byte header";
    case Issue::SwfBadSignature: return "SWF signature is not FWS";
    case Issue::SwfCompressed: return "compressed SWF (CWS/ZWS); decompress before auditing";
    case Issue::SwfLengthMismatch: return "SWF header file length does not match the stream";
    case Issue::RectTruncated: return "bit-packed RECT extends past the end of the stream";
    case Issue::RectInvalid: return "RECT structure is invalid";
    case Issue::TagHeaderTruncated: return "tag header is truncated";
    case Issue::TagLongLengthTruncated: return "long tag length field is truncated";
    case Issue::TagBodyTruncated: return "tag body exceeds the available stream bytes";
    case Issue::TagCountLimit: return "tag scan reached the configured safety limit";
    case Issue::DoabcFlagsTruncated: return "DoABC tag is shorter than its 4 flag bytes";
    case Issue::DoabcNameUnterminated: return "DoABC name string is not NUL terminated";
    case Issue::DoabcPayloadEmpty: return "DoABC tag contains no ABC bytes";
    case Issue::AbcHeaderTruncated: return "ABC header (minor/major version) is truncated";
    case Issue::Leb128TooManyBytes: return "LEB128 integer uses more than 5 bytes";
    case Issue::Leb128Overflow: return "LEB128 value exceeds the declared integer width";
    case Issue::Leb128NonCanonical: return "non-canonical LEB128 encoding (redundant group)";
    case Issue::AbcTruncated: return "ABC record is truncated";
    case Issue::AbcCountLimit: return "ABC element count exceeds the safety cap";
    case Issue::StringTruncated: return "ABC string_info bytes are truncated";
    case Issue::DoubleTruncated: return "ABC double constant is truncated";
    case Issue::NamespaceKindInvalid: return "unknown namespace_info kind";
    case Issue::NamespaceRefOutOfRange: return "namespace references an invalid string index";
    case Issue::NsSetTruncated: return "ns_set_info is truncated";
    case Issue::NsSetRefOutOfRange: return "ns_set references an invalid namespace index";
    case Issue::MultinameKindInvalid: return "unknown multiname_info kind";
    case Issue::MultinameRefOutOfRange: return "multiname cross-pool index is out of range";
    case Issue::MethodTruncated: return "method_info record is truncated";
    case Issue::MethodIndexRefOutOfRange: return "0-based method/class reference is out of range";
    case Issue::MetadataTruncated: return "metadata_info record is truncated";
    case Issue::InstanceTruncated: return "instance_info record is truncated";
    case Issue::ClassTruncated: return "class_info record is truncated";
    case Issue::ScriptTruncated: return "script_info record is truncated";
    case Issue::BodyTruncated: return "method_body_info record is truncated";
    case Issue::TraitTruncated: return "trait_info record is truncated";
    case Issue::TraitKindInvalid: return "unknown trait kind";
    case Issue::ConstantRefOutOfRange: return "default/optional constant pool index is invalid";
    case Issue::SuperChainCycle: return "instance super_name inheritance chain contains a cycle";
    case Issue::StringRefOutOfRange: return "string pool index is out of range";
    case Issue::TraitRefOutOfRange: return "trait method/class/function reference is out of range";
    case Issue::ExceptionTableTruncated: return "exception_info table is truncated";
    case Issue::ExceptionRangeInvalid: return "exception range violates from < to <= code_len";
    case Issue::ExceptionTargetNotBoundary: return "exception target does not point at an instruction start";
    case Issue::CodeTruncated: return "method code block is truncated";
    case Issue::OpcodeIllegal: return "illegal/unknown AVM2 opcode byte";
    case Issue::InstructionTruncated: return "instruction operands run past code end";
    case Issue::LookupswitchTruncated: return "lookupswitch operands are truncated";
    case Issue::BranchTargetOutOfCode: return "branch target lies outside the code block";
    case Issue::BranchTargetNotInstructionStart:
        return "s24 branch target does not land on an instruction boundary";
    case Issue::StackUnderflow: return "abstract operand stack underflow";
    case Issue::StackOverflowMaxStack: return "operand stack depth exceeds max_stack";
    case Issue::ScopeUnderflow: return "abstract scope stack underflow";
    case Issue::ScopeOverflowMaxDepth: return "scope depth exceeds max_scope_depth";
    case Issue::LocalSlotOutOfRange: return "local register slot index exceeds local_count";
    case Issue::InstructionPoolIndexOutOfRange:
        return "instruction references an invalid constant pool index";
    case Issue::AnalysisStateLimit: return "abstract analysis reached its path-state cap";
    }
    return "unknown issue";
}

bool AuditReport::has(Issue issue) const { return find(issue) != nullptr; }

std::size_t AuditReport::count(Issue issue) const {
    std::size_t result = 0;
    for (const Finding& finding : findings) {
        if (finding.issue == issue) ++result;
    }
    return result;
}

const Finding* AuditReport::find(Issue issue) const {
    for (const Finding& finding : findings) {
        if (finding.issue == issue) return &finding;
    }
    return nullptr;
}

std::string formatFinding(const Finding& f) {
    std::ostringstream out;
    out << f.code;
    if (f.swfOffset != 0 || f.abcOffset != 0) {
        out << " @";
        if (f.swfOffset != 0) out << "swf=" << f.swfOffset << " ";
        out << "abc=" << f.abcOffset;
    }
    if (!f.detail.empty()) out << " (" << f.detail << ")";
    out << ": " << f.message;
    return out.str();
}

namespace {

std::string hexByte(std::uint8_t value) {
    static const char digits[] = "0123456789ABCDEF";
    std::string result(2, '0');
    result[0] = digits[(value >> 4) & 0x0F];
    result[1] = digits[value & 0x0F];
    return result;
}

Finding makeFinding(Issue issue, std::size_t abcOffset, std::string detail) {
    Finding finding;
    finding.issue = issue;
    finding.code = issueName(issue);
    finding.message = issueMessage(issue);
    finding.detail = std::move(detail);
    finding.abcOffset = abcOffset;
    return finding;
}

void dedupeFindings(std::vector<Finding>& findings) {
    std::vector<Finding> unique;
    unique.reserve(findings.size());
    std::set<std::tuple<int, std::size_t, std::size_t, std::uint32_t, std::string>> seen;
    for (Finding& finding : findings) {
        auto key = std::make_tuple(static_cast<int>(finding.issue),
                                   finding.swfOffset, finding.abcOffset,
                                   finding.tagIndex, finding.detail);
        if (seen.insert(key).second) unique.push_back(std::move(finding));
    }
    findings.swap(unique);
}

// ---------------------------------------------------------------------------
// Bounds-checked byte cursor with strict 1..5 byte LEB128 decoding.
// ---------------------------------------------------------------------------

enum class LebStatus { Ok, Truncated, TooManyBytes, Overflow, NonCanonical };

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size, bool strictCanonical)
        : data_(data), size_(size), strictCanonical_(strictCanonical) {}

    std::size_t pos() const { return pos_; }
    std::size_t remaining() const { return size_ - pos_; }
    void seek(std::size_t position) { pos_ = std::min(position, size_); }

    bool readU8(std::uint8_t& value) {
        if (remaining() < 1) return false;
        value = data_[pos_++];
        return true;
    }

    bool readU16Le(std::uint16_t& value) {
        if (remaining() < 2) return false;
        value = static_cast<std::uint16_t>(data_[pos_] |
                                           (static_cast<std::uint16_t>(data_[pos_ + 1]) << 8));
        pos_ += 2;
        return true;
    }

    bool readU32Le(std::uint32_t& value) {
        if (remaining() < 4) return false;
        value = static_cast<std::uint32_t>(data_[pos_]) |
                (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8) |
                (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16) |
                (static_cast<std::uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    bool readS24(std::int32_t& value) {
        if (remaining() < 3) return false;
        std::uint32_t raw = static_cast<std::uint32_t>(data_[pos_]) |
                            (static_cast<std::uint32_t>(data_[pos_ + 1]) << 8) |
                            (static_cast<std::uint32_t>(data_[pos_ + 2]) << 16);
        pos_ += 3;
        if ((raw & 0x00800000u) != 0) raw |= 0xFF000000u;
        value = static_cast<std::int32_t>(raw);
        return true;
    }

    const std::uint8_t* readBytes(std::size_t length) {
        if (length > remaining()) return nullptr;
        const std::uint8_t* result = data_ + pos_;
        pos_ += length;
        return result;
    }

    // Decode an unsigned LEB128 value.  At most five bytes are accepted; the
    // fifth byte may only carry payload bits inside maxBits.  With strict
    // canonical mode, a multi-byte encoding whose final payload group is zero
    // is rejected as redundant.
    LebStatus readLeb(std::uint32_t maxBits, std::uint64_t& value,
                      std::size_t& bytesUsed) {
        std::uint64_t result = 0;
        std::size_t index = 0;
        for (; index < 5; ++index) {
            if (remaining() < 1) return LebStatus::Truncated;
            std::uint8_t byte = data_[pos_++];
            std::uint64_t payload = byte & 0x7Fu;
            result |= payload << (7u * index);
            if ((byte & 0x80u) == 0) {
                bytesUsed = index + 1;
                std::uint64_t allowedMask =
                    (maxBits >= 64) ? std::numeric_limits<std::uint64_t>::max()
                                    : ((std::uint64_t(1) << maxBits) - 1);
                if ((result & ~allowedMask) != 0) return LebStatus::Overflow;
                if (strictCanonical_ && bytesUsed > 1 && payload == 0) {
                    return LebStatus::NonCanonical;
                }
                value = result;
                return LebStatus::Ok;
            }
        }
        // All five bytes carried the continuation bit: a sixth byte is needed.
        return LebStatus::TooManyBytes;
    }

    bool readU30(std::uint32_t& value) {
        std::uint64_t decoded = 0;
        std::size_t used = 0;
        if (readLeb(30, decoded, used) != LebStatus::Ok) return false;
        value = static_cast<std::uint32_t>(decoded);
        return true;
    }

    bool readU32Var(std::uint32_t& value) {
        std::uint64_t decoded = 0;
        std::size_t used = 0;
        if (readLeb(32, decoded, used) != LebStatus::Ok) return false;
        value = static_cast<std::uint32_t>(decoded);
        return true;
    }

    bool readS32Var(std::int32_t& value) {
        std::uint32_t decoded = 0;
        if (!readU32Var(decoded)) return false;
        value = static_cast<std::int32_t>(decoded);
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    bool strictCanonical_;
};

// ---------------------------------------------------------------------------
// Opcode table (wire byte -> mnemonic + operand layout)
// ---------------------------------------------------------------------------

enum class Fmt : std::uint8_t {
    None,
    U8,
    S16,
    U30,
    U30x2,
    S24,
    Switch,
    U8U30
};

struct OpInfo {
    const char* name;
    Fmt format;
};

const std::array<OpInfo, 256>& opcodeTable() {
    static const std::array<OpInfo, 256> table = [] {
        std::array<OpInfo, 256> t{};
        auto set = [&](std::uint8_t op, const char* name, Fmt fmt) {
            t[op] = OpInfo{name, fmt};
        };
        using namespace op;
        set(BKPT, "bkpt", Fmt::None);
        set(NOP, "nop", Fmt::None);
        set(THROW, "throw", Fmt::None);
        set(GETSUPER, "getsuper", Fmt::U30);
        set(SETSUPER, "setsuper", Fmt::U30);
        set(DXNS, "dxns", Fmt::U30);
        set(DXNS2, "dxns2", Fmt::U30);
        set(KILL, "kill", Fmt::U30);
        set(LABEL, "label", Fmt::None);
        set(IFNLT, "ifnlt", Fmt::S24);
        set(IFNLE, "ifnle", Fmt::S24);
        set(IFNGT, "ifngt", Fmt::S24);
        set(IFNGE, "ifnge", Fmt::S24);
        set(JUMP, "jump", Fmt::S24);
        set(IFTRUE, "iftrue", Fmt::S24);
        set(IFFALSE, "iffalse", Fmt::S24);
        set(IFEQ, "ifeq", Fmt::S24);
        set(IFNE, "ifne", Fmt::S24);
        set(IFLT, "iflt", Fmt::S24);
        set(IFLE, "ifle", Fmt::S24);
        set(IFGT, "ifgt", Fmt::S24);
        set(IFGE, "ifge", Fmt::S24);
        set(IFSTRICTEQ, "ifstricteq", Fmt::S24);
        set(IFSTRICTNE, "ifstrictne", Fmt::S24);
        set(LOOKUPSWITCH, "lookupswitch", Fmt::Switch);
        set(PUSHWITH, "pushwith", Fmt::None);
        set(POPSCOPE, "popscope", Fmt::None);
        set(NEXTNAME, "nextname", Fmt::None);
        set(HASNEXT, "hasnext", Fmt::None);
        set(PUSHNULL, "pushnull", Fmt::None);
        set(PUSHUNDEFINED, "pushundefined", Fmt::None);
        set(NEXTVALUE, "nextvalue", Fmt::None);
        set(PUSHBYTE, "pushbyte", Fmt::U8);
        set(PUSHSHORT, "pushshort", Fmt::S16);
        set(PUSHTRUE, "pushtrue", Fmt::None);
        set(PUSHFALSE, "pushfalse", Fmt::None);
        set(POP, "pop", Fmt::None);
        set(DUP, "dup", Fmt::None);
        set(SWAP, "swap", Fmt::None);
        set(PUSHSTRING, "pushstring", Fmt::U30);
        set(PUSHINT, "pushint", Fmt::U30);
        set(PUSHUINT, "pushuint", Fmt::U30);
        set(PUSHDOUBLE, "pushdouble", Fmt::U30);
        set(PUSHSCOPE, "pushscope", Fmt::None);
        set(PUSHNAMESPACE, "pushnamespace", Fmt::U30);
        set(HASNEXT2, "hasnext2", Fmt::U30x2);
        set(PUSHDECIMAL, "pushdecimal", Fmt::U30);
        set(NEWFUNCTION, "newfunction", Fmt::U30);
        set(CALL, "call", Fmt::U30);
        set(CONSTRUCT, "construct", Fmt::U30);
        set(GETDESCENDANTS, "getdescendants", Fmt::U30);
        set(NEWCATCH, "newcatch", Fmt::U30);
        set(NEWDICT, "newdict", Fmt::U30);
        set(RETURNVOID, "returnvoid", Fmt::None);
        set(RETURNVALUE, "returnvalue", Fmt::None);
        set(CONSTRUCTSUPER, "constructsuper", Fmt::U30);
        set(CONSTRUCTPROP, "constructprop", Fmt::U30x2);
        set(CALLSUPER, "callsuper", Fmt::U30x2);
        set(CALLPROPLEX, "callproplex", Fmt::U30x2);
        set(CALLSTATIC, "callstatic", Fmt::U30x2);
        set(CALLPROPERTY, "callproperty", Fmt::U30x2);
        set(CALLPROPVOID, "callpropvoid", Fmt::U30x2);
        set(CALLMETHOD, "callmethod", Fmt::U30x2);
        set(CALLSUPERVOID, "callsupervoid", Fmt::U30x2);
        set(NEWOBJECT, "newobject", Fmt::U30);
        set(NEWARRAY, "newarray", Fmt::U30);
        set(NEWACTIVATION, "newactivation", Fmt::None);
        set(NEWCLASS, "newclass", Fmt::U30);
        set(GETLEX, "getlex", Fmt::U30);
        set(SETLEX, "setlex", Fmt::U30);
        set(GETLOCAL, "getlocal", Fmt::U30);
        set(SETLOCAL, "setlocal", Fmt::U30);
        set(GETGLOBAL, "getglobal", Fmt::U30);
        set(SETGLOBAL, "setglobal", Fmt::U30);
        set(GETPROPERTY, "getproperty", Fmt::U30);
        set(SETPROPERTY, "setproperty", Fmt::U30);
        set(INITPROPERTY, "initproperty", Fmt::U30);
        set(DELETEPROPERTY, "deleteproperty", Fmt::U30);
        set(GETSLOT, "getslot", Fmt::U30);
        set(SETSLOT, "setslot", Fmt::U30);
        set(GETGLOBALSLOT, "getglobalslot", Fmt::U30);
        set(SETGLOBALSLOT, "setglobalslot", Fmt::U30);
        set(GETLOCAL0, "getlocal0", Fmt::None);
        set(GETLOCAL1, "getlocal1", Fmt::None);
        set(GETLOCAL2, "getlocal2", Fmt::None);
        set(GETLOCAL3, "getlocal3", Fmt::None);
        set(SETLOCAL0, "setlocal0", Fmt::None);
        set(SETLOCAL1, "setlocal1", Fmt::None);
        set(SETLOCAL2, "setlocal2", Fmt::None);
        set(SETLOCAL3, "setlocal3", Fmt::None);
        set(CONVERT_I, "convert_i", Fmt::None);
        set(CONVERT_U, "convert_u", Fmt::None);
        set(CONVERT_D, "convert_d", Fmt::None);
        set(CONVERT_B, "convert_b", Fmt::None);
        set(CONVERT_O, "convert_o", Fmt::None);
        set(CHECKFILTER, "checkfilter", Fmt::None);
        set(COERCE, "coerce", Fmt::U30);
        set(COERCE_B, "coerce_b", Fmt::None);
        set(COERCE_A, "coerce_a", Fmt::None);
        set(COERCE_I, "coerce_i", Fmt::None);
        set(COERCE_D, "coerce_d", Fmt::None);
        set(COERCE_S, "coerce_s", Fmt::None);
        set(ASTYPE, "astype", Fmt::U30);
        set(ASTYPELATE, "astypelate", Fmt::None);
        set(COERCE_U, "coerce_u", Fmt::None);
        set(COERCE_O, "coerce_o", Fmt::None);
        set(TYPEOF, "typeof", Fmt::None);
        set(BITNOT, "bitnot", Fmt::None);
        set(ADD, "add", Fmt::None);
        set(SUB, "sub", Fmt::None);
        set(MUL, "mul", Fmt::None);
        set(DIV, "div", Fmt::None);
        set(MOD, "mod", Fmt::None);
        set(LSHIFT, "lshift", Fmt::None);
        set(RSHIFT, "rshift", Fmt::None);
        set(URSHIFT, "urshift", Fmt::None);
        set(BITAND, "bitand", Fmt::None);
        set(BITOR, "bitor", Fmt::None);
        set(BITXOR, "bitxor", Fmt::None);
        set(EQUALS, "equals", Fmt::None);
        set(STRICTEQUALS, "strictequals", Fmt::None);
        set(LESSTHAN, "lessthan", Fmt::None);
        set(LESSEQUALS, "lessequals", Fmt::None);
        set(GREATERTHAN, "greaterthan", Fmt::None);
        set(GREATEREQUALS, "greaterequals", Fmt::None);
        set(INCREMENT, "increment", Fmt::None);
        set(DECREMENT, "decrement", Fmt::None);
        set(ADD_I, "add_i", Fmt::None);
        set(SUB_I, "sub_i", Fmt::None);
        set(MUL_I, "mul_i", Fmt::None);
        set(0xF0, "debug", Fmt::U8U30);
        set(0xF1, "debugline", Fmt::U30);
        set(BKPTLINE, "bkptline", Fmt::U30);
        set(0xF3, "debugfile", Fmt::U30);
        return t;
    }();
    return table;
}

const OpInfo* opcodeInfo(std::uint8_t opcode) {
    const OpInfo& info = opcodeTable()[opcode];
    return info.name != nullptr ? &info : nullptr;
}

bool isPlainBranch(std::uint8_t op) {
    return (op >= IFNLT && op <= IFSTRICTNE); // 0x0C..0x1A includes jump 0x10
}

bool isConditionalBranch(std::uint8_t op) {
    return op >= IFNLT && op <= IFSTRICTNE && op != JUMP;
}

// Number of operand-stack slots consumed by a branch instruction itself
// (condition values).  Branch offsets are not stack values.
int branchStackPop(std::uint8_t op) {
    if (op == IFTRUE || op == IFFALSE) return 1;
    if (isConditionalBranch(op)) return 2;
    return 0; // jump
}

// Runtime name/namespace slots pushed for late-bound multiname components in
// property/call instructions.  See AVM2 multiname semantics.
int lateNameSlots(const CPoolModel::Multiname& mn) {
    switch (mn.kind) {
    case kMnRTQName:
    case kMnRTQNameA:
        return 1; // runtime namespace
    case kMnMultinameL:
    case kMnMultinameLA:
        return 1; // runtime name
    case kMnRTQNameL:
    case kMnRTQNameLA:
        return 2; // runtime namespace + runtime name
    default:
        return 0;
    }
}

struct StackEffect {
    int pop = 0;
    int push = 0;
    int scopeDelta = 0;
    bool terminates = false;
};

StackEffect instructionEffect(const InstructionModel& ins,
                             const CPoolModel& pool) {
    using namespace op;
    StackEffect effect;
    const std::uint8_t op = ins.opcode;

    if (isPlainBranch(op)) {
        effect.pop = branchStackPop(op);
        return effect;
    }
    if (op == LOOKUPSWITCH) {
        effect.pop = 1; // switch index
        return effect;
    }

    switch (op) {
    case THROW: effect.pop = 1; effect.terminates = true; return effect;
    case RETURNVOID: effect.terminates = true; return effect;
    case RETURNVALUE: effect.pop = 1; effect.terminates = true; return effect;

    case POP: effect.pop = 1; return effect;
    case DUP: effect.push = 1; return effect;
    case SWAP: effect.pop = 2; effect.push = 2; return effect;

    case PUSHNULL: case PUSHUNDEFINED: case PUSHTRUE: case PUSHFALSE:
    case PUSHBYTE: case PUSHSHORT:
    case PUSHSTRING: case PUSHINT: case PUSHUINT: case PUSHDOUBLE:
    case PUSHNAMESPACE:
        effect.push = 1;
        return effect;

    case PUSHSCOPE: case PUSHWITH:
        effect.pop = 1;       // scope object consumed from operand stack
        effect.scopeDelta = 1;
        return effect;
    case POPSCOPE:
        effect.scopeDelta = -1;
        return effect;

    case GETLOCAL: case GETLOCAL0: case GETLOCAL1: case GETLOCAL2: case GETLOCAL3:
    case GETSLOT: case GETGLOBALSLOT:
    case GETLEX: case GETGLOBAL:
    case GETPROPERTY: case GETDESCENDANTS:
    case GETSUPER:
    case COERCE: case ASTYPE:
    case CONVERT_I: case CONVERT_U: case CONVERT_D: case CONVERT_B: case CONVERT_O:
    case COERCE_B: case COERCE_A: case COERCE_I: case COERCE_D: case COERCE_S:
    case COERCE_U: case COERCE_O: case ASTYPELATE:
    case TYPEOF: case BITNOT: case CHECKFILTER:
    case NEWACTIVATION: case NEWFUNCTION:
        effect.push = 1;
        if (op == GETPROPERTY || op == GETDESCENDANTS || op == GETSUPER ||
            op == COERCE || op == ASTYPE) {
            effect.pop = 1; // receiver/value
            if (!ins.operands.empty() && ins.operands[0] < pool.multinames.size()) {
                effect.pop += lateNameSlots(pool.multinames[ins.operands[0]]);
            }
        }
        return effect;

    case SETLOCAL: case SETLOCAL0: case SETLOCAL1: case SETLOCAL2: case SETLOCAL3:
    case SETSLOT: case SETGLOBALSLOT:
    case SETLEX: case SETGLOBAL:
        effect.pop = 1;
        return effect;

    case SETPROPERTY: case INITPROPERTY: case SETSUPER:
        effect.pop = 2; // receiver + value
        if (!ins.operands.empty() && ins.operands[0] < pool.multinames.size()) {
            effect.pop += lateNameSlots(pool.multinames[ins.operands[0]]);
        }
        return effect;

    case DELETEPROPERTY:
        effect.pop = 1;
        if (!ins.operands.empty() && ins.operands[0] < pool.multinames.size()) {
            effect.pop += lateNameSlots(pool.multinames[ins.operands[0]]);
        }
        effect.push = 1; // boolean result
        return effect;

    case NEWOBJECT: case NEWARRAY: case NEWDICT:
        effect.pop = static_cast<int>(ins.operands.empty() ? 0 : ins.operands[0]);
        effect.push = 1;
        return effect;
    case CALL: case CONSTRUCT: case CONSTRUCTSUPER:
        effect.pop = 1 + static_cast<int>(ins.operands.empty() ? 0 : ins.operands[0]);
        effect.push = 1;
        return effect;
    case CALLSTATIC:
        effect.pop = static_cast<int>(ins.operands.size() > 1 ? ins.operands[1] : 0);
        effect.push = 1;
        return effect;
    case CALLPROPERTY: case CALLPROPLEX: case CALLPROPVOID:
    case CONSTRUCTPROP: case CALLSUPER: case CALLSUPERVOID:
    case CALLMETHOD:
    {
        std::uint32_t argc = ins.operands.size() > 1 ? ins.operands[1] : 0;
        int extras = 0;
        if (!ins.operands.empty() && ins.operands[0] < pool.multinames.size()) {
            extras = lateNameSlots(pool.multinames[ins.operands[0]]);
        }
        effect.pop = 1 + extras + static_cast<int>(argc); // receiver + runtime names + args
        effect.push = (op == CALLPROPVOID || op == CALLSUPERVOID) ? 0 : 1;
        return effect;
    }

    // Binary arithmetic/comparison/logic operators: two values in, one out.
    case ADD: case SUB: case MUL: case DIV: case MOD:
    case LSHIFT: case RSHIFT: case URSHIFT:
    case BITAND: case BITOR: case BITXOR:
    case EQUALS: case STRICTEQUALS:
    case LESSTHAN: case LESSEQUALS: case GREATERTHAN: case GREATEREQUALS:
    case ADD_I: case SUB_I: case MUL_I:
        effect.pop = 2;
        effect.push = 1;
        return effect;

    case INCREMENT: case DECREMENT:
        effect.pop = 1;
        effect.push = 1;
        return effect;

    default:
        // Unknown/unmodeled opcode: keep height unchanged (conservative for
        // underflow detection; boundary decoding still validated).
        return effect;
    }
}

// ---------------------------------------------------------------------------
// Bytecode verification: boundary map, branch/exception checks and a
// path-sensitive abstract operand-stack / scope-height simulation.
// ---------------------------------------------------------------------------

struct SimState {
    std::uint32_t offset;
    std::int32_t stackHeight;
    std::int32_t scopeDepth;
    bool operator<(const SimState& other) const {
        return std::tie(offset, stackHeight, scopeDepth) <
               std::tie(other.offset, other.stackHeight, other.scopeDepth);
    }
};

void verifyBody(BodyModel& body, const CPoolModel& pool,
                std::uint32_t methodCount, std::uint32_t classCount,
                const AuditOptions& options, std::vector<Finding>& out) {
    const std::vector<std::uint8_t>& code = body.code;
    const std::size_t codeLength = code.size();
    std::set<std::pair<Issue, std::size_t>> reported;

    auto report = [&](Issue issue, std::uint32_t offset, std::string detail) {
        auto key = std::make_pair(issue, static_cast<std::size_t>(offset));
        if (reported.insert(key).second) {
            out.push_back(makeFinding(issue, body.codeOffset + offset, std::move(detail)));
        }
    };

    // --- Linear sweep: decode every instruction and build the boundary set.
    Reader cursor(code.data(), code.size(), options.strictLeb128);
    std::unordered_set<std::uint32_t> boundaries;
    std::unordered_map<std::uint32_t, std::size_t> indexByOffset;
    bool sweepOk = true;

    while (cursor.remaining() > 0) {
        const std::uint32_t offset = static_cast<std::uint32_t>(cursor.pos());
        boundaries.insert(offset);
        indexByOffset.emplace(offset, body.instructions.size());

        std::uint8_t opcode = 0;
        if (!cursor.readU8(opcode)) {
            report(Issue::CodeTruncated, offset, "cannot read opcode");
            sweepOk = false;
            break;
        }

        const OpInfo* info = opcodeInfo(opcode);
        if (info == nullptr) {
            report(Issue::OpcodeIllegal, offset,
                   "opcode 0x" + hexByte(opcode) + " is not a defined AVM2 opcode");
            sweepOk = false;
            break;
        }

        InstructionModel ins;
        ins.offset = offset;
        ins.opcode = opcode;
        ins.mnemonic = info->name;
        bool decodeOk = true;
        auto lebIssue = [&](LebStatus status) -> Issue {
            switch (status) {
            case LebStatus::TooManyBytes: return Issue::Leb128TooManyBytes;
            case LebStatus::Overflow: return Issue::Leb128Overflow;
            case LebStatus::NonCanonical: return Issue::Leb128NonCanonical;
            default: return Issue::InstructionTruncated;
            }
        };

        switch (info->format) {
        case Fmt::None:
            break;
        case Fmt::U8: {
            std::uint8_t value = 0;
            if (!cursor.readU8(value)) { decodeOk = false; break; }
            ins.operands.push_back(value);
            ins.signedOperands.push_back(static_cast<std::int32_t>(
                static_cast<std::int8_t>(value)));
            break;
        }
        case Fmt::S16: {
            std::uint16_t raw = 0;
            if (!cursor.readU16Le(raw)) { decodeOk = false; break; }
            ins.operands.push_back(raw);
            ins.signedOperands.push_back(static_cast<std::int32_t>(
                static_cast<std::int16_t>(raw)));
            break;
        }
        case Fmt::U30: {
            std::uint32_t value = 0;
            std::uint64_t decoded = 0;
            std::size_t used = 0;
            LebStatus status = cursor.readLeb(30, decoded, used);
            if (status != LebStatus::Ok) {
                report(lebIssue(status), offset,
                       std::string("u30 operand in ") + info->name);
                decodeOk = false;
                break;
            }
            value = static_cast<std::uint32_t>(decoded);
            ins.operands.push_back(value);
            break;
        }
        case Fmt::U30x2: {
            for (int i = 0; i < 2; ++i) {
                std::uint64_t decoded = 0;
                std::size_t used = 0;
                LebStatus status = cursor.readLeb(30, decoded, used);
                if (status != LebStatus::Ok) {
                    report(lebIssue(status), offset,
                           std::string("u30 operand in ") + info->name);
                    decodeOk = false;
                    break;
                }
                ins.operands.push_back(static_cast<std::uint32_t>(decoded));
            }
            break;
        }
        case Fmt::S24: {
            std::int32_t value = 0;
            if (!cursor.readS24(value)) { decodeOk = false; break; }
            ins.signedOperands.push_back(value);
            ins.operands.push_back(static_cast<std::uint32_t>(value));
            break;
        }
        case Fmt::U8U30: {
            std::uint8_t kind = 0;
            if (!cursor.readU8(kind)) { decodeOk = false; break; }
            std::uint64_t decoded = 0;
            std::size_t used = 0;
            LebStatus status = cursor.readLeb(30, decoded, used);
            if (status != LebStatus::Ok) {
                report(lebIssue(status), offset, "debug operand");
                decodeOk = false;
                break;
            }
            ins.operands.push_back(kind);
            ins.operands.push_back(static_cast<std::uint32_t>(decoded));
            break;
        }
        case Fmt::Switch: {
            std::int32_t defaultOffset = 0;
            std::uint32_t caseCount = 0;
            if (!cursor.readS24(defaultOffset)) { decodeOk = false; break; }
            std::uint64_t countDecoded = 0;
            std::size_t used = 0;
            LebStatus status = cursor.readLeb(30, countDecoded, used);
            if (status != LebStatus::Ok) {
                report(lebIssue(status), offset, "lookupswitch case count");
                decodeOk = false;
                break;
            }
            caseCount = static_cast<std::uint32_t>(countDecoded);
            if (caseCount > options.maxPoolEntries) {
                report(Issue::LookupswitchTruncated, offset,
                       "lookupswitch case count " + std::to_string(caseCount) +
                       " exceeds safety cap");
                decodeOk = false;
                break;
            }
            ins.signedOperands.push_back(defaultOffset);
            ins.operands.push_back(caseCount);
            for (std::uint32_t i = 0; i < caseCount; ++i) {
                std::int32_t caseOffset = 0;
                if (!cursor.readS24(caseOffset)) {
                    report(Issue::LookupswitchTruncated, offset,
                           "truncated lookupswitch case " + std::to_string(i));
                    decodeOk = false;
                    break;
                }
                ins.signedOperands.push_back(caseOffset);
            }
            break;
        }
        }

        if (!decodeOk) {
            sweepOk = false;
            break;
        }

        ins.length = static_cast<std::uint32_t>(cursor.pos() - offset);
        body.instructions.push_back(std::move(ins));
    }

    // --- Resolve and validate every branch target against boundaries. -----
    auto resolveTarget = [&](const InstructionModel& ins,
                             std::int32_t relative,
                             std::vector<std::uint32_t>& targets) {
        std::int64_t target64 = static_cast<std::int64_t>(ins.offset) + relative;
        if (target64 < 0 || target64 > static_cast<std::int64_t>(codeLength)) {
            report(Issue::BranchTargetOutOfCode, ins.offset,
                   ins.mnemonic + " target=" + std::to_string(target64) +
                   " outside code_len=" + std::to_string(codeLength));
            return;
        }
        std::uint32_t target = static_cast<std::uint32_t>(target64);
        if (target == codeLength || boundaries.find(target) == boundaries.end()) {
            std::string hint;
            for (const InstructionModel& candidate : body.instructions) {
                if (candidate.offset <= target) {
                    hint = " nearest instruction start=" +
                           std::to_string(candidate.offset) + " (target is +" +
                           std::to_string(target - candidate.offset) + " bytes in)";
                } else {
                    break;
                }
            }
            report(Issue::BranchTargetNotInstructionStart, ins.offset,
                   ins.mnemonic + " s24 target=" + std::to_string(target) + hint);
            return;
        }
        targets.push_back(target);
    };

    if (sweepOk) {
        for (InstructionModel& ins : body.instructions) {
            if (isPlainBranch(ins.opcode) && !ins.signedOperands.empty()) {
                resolveTarget(ins, ins.signedOperands[0], ins.targets);
            } else if (ins.opcode == LOOKUPSWITCH) {
                for (std::size_t i = 0; i < ins.signedOperands.size(); ++i) {
                    resolveTarget(ins, ins.signedOperands[i], ins.targets);
                }
            }
        }
    }

    // --- Exception table checks: from < to <= code_len, target boundary. --
    for (const ExceptionModel& ex : body.exceptions) {
        if (!(ex.from < ex.to) || ex.to > codeLength) {
            report(Issue::ExceptionRangeInvalid, 0,
                   "exception from=" + std::to_string(ex.from) +
                   " to=" + std::to_string(ex.to) +
                   " code_len=" + std::to_string(codeLength));
        } else if (ex.from >= codeLength ||
                   boundaries.find(ex.from) == boundaries.end()) {
            report(Issue::ExceptionRangeInvalid, 0,
                   "exception from=" + std::to_string(ex.from) +
                   " is not an instruction boundary");
        }
        if (ex.target >= codeLength ||
            boundaries.find(ex.target) == boundaries.end()) {
            report(Issue::ExceptionTargetNotBoundary, 0,
                   "exception target=" + std::to_string(ex.target) +
                   " code_len=" + std::to_string(codeLength));
        }
    }

    // --- Instruction-level index / local slot checks. ---------------------
    const std::uint32_t stringCount = static_cast<std::uint32_t>(pool.strings.size() - 1);
    const std::uint32_t intCount = static_cast<std::uint32_t>(pool.integers.size() - 1);
    const std::uint32_t uintCount = static_cast<std::uint32_t>(pool.uintegers.size() - 1);
    const std::uint32_t doubleCount = static_cast<std::uint32_t>(pool.doubles.size() - 1);
    const std::uint32_t nsCount = static_cast<std::uint32_t>(pool.namespaces.size() - 1);
    const std::uint32_t mnCount = static_cast<std::uint32_t>(pool.multinames.size() - 1);

    auto checkPoolIndex = [&](const InstructionModel& ins, std::uint32_t index,
                              std::uint32_t count, const char* poolName) {
        if (index == 0 || index > count) {
            report(Issue::InstructionPoolIndexOutOfRange, ins.offset,
                   std::string(ins.mnemonic) + " " + poolName + " index=" +
                   std::to_string(index) + " out of range (count=" +
                   std::to_string(count) + ")");
        }
    };
    auto checkMnOperand = [&](const InstructionModel& ins, std::uint32_t index) {
        if (index == 0 || index > mnCount) {
            report(Issue::InstructionPoolIndexOutOfRange, ins.offset,
                   std::string(ins.mnemonic) + " multiname index=" +
                   std::to_string(index) + " out of range (multiname_count=" +
                   std::to_string(mnCount) + ")");
        }
    };

    if (sweepOk) {
        for (const InstructionModel& ins : body.instructions) {
            const std::uint8_t op = ins.opcode;
            switch (op) {
            case GETLOCAL:
            case SETLOCAL:
            case KILL:
                if (!ins.operands.empty() && ins.operands[0] >= body.localCount) {
                    report(Issue::LocalSlotOutOfRange, ins.offset,
                           ins.mnemonic + " slot=" + std::to_string(ins.operands[0]) +
                           " local_count=" + std::to_string(body.localCount));
                }
                break;
            case GETLOCAL0: case GETLOCAL1: case GETLOCAL2: case GETLOCAL3:
                if (static_cast<std::uint32_t>(op - GETLOCAL0) >= body.localCount) {
                    report(Issue::LocalSlotOutOfRange, ins.offset,
                           ins.mnemonic + " slot=" + std::to_string(op - GETLOCAL0) +
                           " local_count=" + std::to_string(body.localCount));
                }
                break;
            case SETLOCAL0: case SETLOCAL1: case SETLOCAL2: case SETLOCAL3:
                if (static_cast<std::uint32_t>(op - SETLOCAL0) >= body.localCount) {
                    report(Issue::LocalSlotOutOfRange, ins.offset,
                           ins.mnemonic + " slot=" + std::to_string(op - SETLOCAL0) +
                           " local_count=" + std::to_string(body.localCount));
                }
                break;
            case HASNEXT2:
                for (std::uint32_t slot : ins.operands) {
                    if (slot >= body.localCount) {
                        report(Issue::LocalSlotOutOfRange, ins.offset,
                               "hasnext2 slot=" + std::to_string(slot) +
                               " local_count=" + std::to_string(body.localCount));
                    }
                }
                break;
            case PUSHSTRING:
                if (!ins.operands.empty()) checkPoolIndex(ins, ins.operands[0], stringCount, "string");
                break;
            case PUSHINT:
                if (!ins.operands.empty()) checkPoolIndex(ins, ins.operands[0], intCount, "int");
                break;
            case PUSHUINT:
                if (!ins.operands.empty()) checkPoolIndex(ins, ins.operands[0], uintCount, "uint");
                break;
            case PUSHDOUBLE:
                if (!ins.operands.empty()) checkPoolIndex(ins, ins.operands[0], doubleCount, "double");
                break;
            case PUSHNAMESPACE:
                if (!ins.operands.empty()) checkPoolIndex(ins, ins.operands[0], nsCount, "namespace");
                break;
            case DXNS:
                if (!ins.operands.empty()) checkPoolIndex(ins, ins.operands[0], stringCount, "string");
                break;
            case NEWFUNCTION:
                if (!ins.operands.empty() && ins.operands[0] >= methodCount) {
                    report(Issue::MethodIndexRefOutOfRange, ins.offset,
                           "newfunction method index=" + std::to_string(ins.operands[0]) +
                           " method_count=" + std::to_string(methodCount));
                }
                break;
            case NEWCLASS:
                if (!ins.operands.empty() && ins.operands[0] >= classCount) {
                    report(Issue::MethodIndexRefOutOfRange, ins.offset,
                           "newclass class index=" + std::to_string(ins.operands[0]) +
                           " class_count=" + std::to_string(classCount));
                }
                break;
            case NEWCATCH:
                if (!ins.operands.empty() &&
                    ins.operands[0] >= body.exceptions.size()) {
                    report(Issue::InstructionPoolIndexOutOfRange, ins.offset,
                           "newcatch exception index=" + std::to_string(ins.operands[0]) +
                           " exception_count=" + std::to_string(body.exceptions.size()));
                }
                break;
            case GETSUPER: case SETSUPER: case DXNS2:
            case GETDESCENDANTS: case COERCE: case ASTYPE:
            case GETLEX: case SETLEX: case GETGLOBAL: case SETGLOBAL:
            case GETPROPERTY: case SETPROPERTY: case INITPROPERTY:
            case DELETEPROPERTY:
                if (!ins.operands.empty()) checkMnOperand(ins, ins.operands[0]);
                break;
            case CONSTRUCTPROP: case CALLSUPER: case CALLPROPLEX:
            case CALLPROPERTY: case CALLPROPVOID:
            case CALLSUPERVOID:
                if (!ins.operands.empty()) checkMnOperand(ins, ins.operands[0]);
                break;
            case CALLSTATIC:
                // First operand is a 0-based method_info index.
                if (!ins.operands.empty() && ins.operands[0] >= methodCount) {
                    report(Issue::MethodIndexRefOutOfRange, ins.offset,
                           "callstatic method index=" + std::to_string(ins.operands[0]) +
                           " method_count=" + std::to_string(methodCount));
                }
                break;
            default:
                break;
            }
        }
    }

    // --- Path-sensitive abstract stack/scope height simulation. -------------
    if (!options.verifyBytecode || !sweepOk || body.instructions.empty()) {
        return;
    }

    std::set<SimState> visited;
    std::vector<SimState> worklist;
    auto enqueue = [&](std::uint32_t offset, std::int32_t stack,
                        std::int32_t scope) {
        SimState state{offset, stack, scope};
        if (visited.insert(state).second) worklist.push_back(state);
    };

    if (body.initScopeDepth > body.maxScopeDepth) {
        report(Issue::ScopeOverflowMaxDepth, 0,
               "init_scope_depth=" + std::to_string(body.initScopeDepth) +
               " > max_scope_depth=" + std::to_string(body.maxScopeDepth));
    }

    enqueue(0, 0, static_cast<std::int32_t>(body.initScopeDepth));
    for (const ExceptionModel& ex : body.exceptions) {
        if (ex.target < codeLength &&
            boundaries.find(ex.target) != boundaries.end()) {
            // Handler entry receives the thrown exception object.
            enqueue(ex.target, 1,
                    static_cast<std::int32_t>(body.initScopeDepth));
        }
    }

    std::size_t processed = 0;
    bool limitHit = false;
    while (!worklist.empty()) {
        SimState state = worklist.back();
        worklist.pop_back();
        if (++processed > options.maxPathStatesPerBody) {
            report(Issue::AnalysisStateLimit, 0,
                   "path-state cap " + std::to_string(options.maxPathStatesPerBody) +
                   " exceeded");
            limitHit = true;
            break;
        }

        auto found = indexByOffset.find(state.offset);
        if (found == indexByOffset.end()) continue;
        const InstructionModel& ins = body.instructions[found->second];
        StackEffect effect = instructionEffect(ins, pool);

        const bool stackUnderflow = state.stackHeight < effect.pop;
        if (stackUnderflow) {
            report(Issue::StackUnderflow, ins.offset,
                   ins.mnemonic + " requires " + std::to_string(effect.pop) +
                   " stack slot(s) but path height is " +
                   std::to_string(state.stackHeight));
        }
        std::int32_t nextStack = state.stackHeight - effect.pop + effect.push;
        if (nextStack > static_cast<std::int32_t>(body.maxStack)) {
            report(Issue::StackOverflowMaxStack, ins.offset,
                   ins.mnemonic + " stack depth " + std::to_string(nextStack) +
                   " exceeds max_stack=" + std::to_string(body.maxStack));
        }

        std::int32_t nextScope = state.scopeDepth + effect.scopeDelta;
        const bool scopeUnderflow = nextScope < 0;
        if (scopeUnderflow) {
            report(Issue::ScopeUnderflow, ins.offset,
                   ins.mnemonic + " scope depth would become " +
                   std::to_string(nextScope));
        }
        if (nextScope > static_cast<std::int32_t>(body.maxScopeDepth)) {
            report(Issue::ScopeOverflowMaxDepth, ins.offset,
                   ins.mnemonic + " scope depth " + std::to_string(nextScope) +
                   " exceeds max_scope_depth=" +
                   std::to_string(body.maxScopeDepth));
        }

        // A path that already underflowed has no meaningful height to
        // propagate; further findings on it would be cascading noise.
        if (stackUnderflow || scopeUnderflow) continue;

        const std::uint32_t nextOffset = ins.offset + ins.length;
        auto fallthrough = [&]() {
            if (found->second + 1 < body.instructions.size()) {
                const InstructionModel& next = body.instructions[found->second + 1];
                enqueue(next.offset, nextStack, nextScope);
            } else if (nextOffset < codeLength) {
                enqueue(nextOffset, nextStack, nextScope);
            }
        };

        if (ins.opcode == JUMP) {
            for (std::uint32_t target : ins.targets) {
                enqueue(target, nextStack, nextScope);
            }
        } else if (isConditionalBranch(ins.opcode)) {
            fallthrough();
            for (std::uint32_t target : ins.targets) {
                enqueue(target, nextStack, nextScope);
            }
        } else if (ins.opcode == LOOKUPSWITCH) {
            for (std::uint32_t target : ins.targets) {
                enqueue(target, nextStack, nextScope);
            }
        } else if (!effect.terminates) {
            fallthrough();
        }
    }
    (void)limitHit;
}

// ---------------------------------------------------------------------------
// ABC document parser
// ---------------------------------------------------------------------------

bool knownNamespaceKind(std::uint8_t kind) {
    switch (kind) {
    case kNsNamespace: case kNsPackage: case kNsPackageInternal:
    case kNsProtected: case kNsExplicit: case kNsStaticProtected:
    case kNsPrivate:
        return true;
    default:
        return false;
    }
}

// Map an optional/default constant kind tag to its pool size.  Returns false
// for literal kinds (true/false/null/undefined) or unknown tags.
bool constantPoolSizeForKind(std::uint8_t kind, const CPoolModel& pool,
                             std::uint32_t& count) {
    switch (kind) {
    case 0x01: count = static_cast<std::uint32_t>(pool.strings.size() - 1); return true;
    case 0x03: count = static_cast<std::uint32_t>(pool.integers.size() - 1); return true;
    case 0x04: count = static_cast<std::uint32_t>(pool.uintegers.size() - 1); return true;
    case 0x06: count = static_cast<std::uint32_t>(pool.doubles.size() - 1); return true;
    case 0x08: count = static_cast<std::uint32_t>(pool.namespaces.size() - 1); return true;
    default: return false;
    }
}

class AbcParser {
public:
    AbcParser(const std::uint8_t* data, std::size_t size, const AuditOptions& options)
        : options_(options), reader_(data, size, options.strictLeb128) {}

    AbcDocument document;
    std::vector<Finding> findings;

    bool run() {
        std::uint16_t minor = 0;
        std::uint16_t major = 0;
        if (!reader_.readU16Le(minor) || !reader_.readU16Le(major)) {
            record(Issue::AbcHeaderTruncated, 0, "need 4-byte ABC version header");
            return false;
        }
        document.minorVersion = minor;
        document.majorVersion = major;

        if (!parseCpool()) return false;
        if (!parseMethods()) return false;
        if (!parseMetadata()) return false;
        if (!parseInstancesAndClasses()) return false;
        if (!parseScripts()) return false;
        if (!parseBodies()) return false;
        detectSuperCycles();
        dedupeFindings(findings);
        document.structurallyComplete = true;
        return true;
    }

private:
    AuditOptions options_;
    Reader reader_;

    void record(Issue issue, std::size_t offset, std::string detail) {
        findings.push_back(makeFinding(issue, offset, std::move(detail)));
    }

    bool readU30(std::uint32_t& value, Issue truncIssue = Issue::AbcTruncated) {
        const std::size_t start = reader_.pos();
        std::uint64_t decoded = 0;
        std::size_t used = 0;
        LebStatus status = reader_.readLeb(30, decoded, used);
        if (status == LebStatus::Ok) {
            value = static_cast<std::uint32_t>(decoded);
            return true;
        }
        Issue code = truncIssue;
        if (status == LebStatus::TooManyBytes) code = Issue::Leb128TooManyBytes;
        else if (status == LebStatus::Overflow) code = Issue::Leb128Overflow;
        else if (status == LebStatus::NonCanonical) code = Issue::Leb128NonCanonical;
        const char* statusText =
            status == LebStatus::Truncated ? "truncated" :
            status == LebStatus::TooManyBytes ? "more than 5 bytes" :
            status == LebStatus::Overflow ? "value exceeds width" :
            status == LebStatus::NonCanonical ? "non-canonical encoding" : "unknown";
        record(code, start, std::string("u30 LEB128 decode failed: ") + statusText);
        return false;
    }

    bool readU32Var(std::uint32_t& value) {
        const std::size_t start = reader_.pos();
        std::uint64_t decoded = 0;
        std::size_t used = 0;
        LebStatus status = reader_.readLeb(32, decoded, used);
        if (status == LebStatus::Ok) {
            value = static_cast<std::uint32_t>(decoded);
            return true;
        }
        Issue code = Issue::AbcTruncated;
        if (status == LebStatus::TooManyBytes) code = Issue::Leb128TooManyBytes;
        else if (status == LebStatus::Overflow) code = Issue::Leb128Overflow;
        else if (status == LebStatus::NonCanonical) code = Issue::Leb128NonCanonical;
        const char* statusText =
            status == LebStatus::Truncated ? "truncated" :
            status == LebStatus::TooManyBytes ? "more than 5 bytes" :
            status == LebStatus::Overflow ? "value exceeds width" :
            status == LebStatus::NonCanonical ? "non-canonical encoding" : "unknown";
        record(code, start, std::string("u32 LEB128 decode failed: ") + statusText);
        return false;
    }

    bool readS32Var(std::int32_t& value) {
        std::uint32_t decoded = 0;
        if (!readU32Var(decoded)) return false;
        value = static_cast<std::int32_t>(decoded);
        return true;
    }

    bool checkRef(std::uint32_t index, std::uint32_t count, Issue code,
                  std::size_t offset, const std::string& what) {
        if (index > count) {
            record(code, offset, what + " index=" + std::to_string(index) +
                   " out of range (entry_count=" + std::to_string(count) +
                   ", indices are 1-based; 0 is reserved)");
            return false;
        }
        return true;
    }

    bool readCount(std::uint32_t& count) {
        if (!readU30(count)) return false;
        if (count > options_.maxPoolEntries) {
            record(Issue::AbcCountLimit, reader_.pos(),
                   "element count " + std::to_string(count) +
                   " exceeds cap " + std::to_string(options_.maxPoolEntries));
            return false;
        }
        return true;
    }

    std::uint32_t stringCount() const {
        return static_cast<std::uint32_t>(document.cpool.strings.size() - 1);
    }
    std::uint32_t namespaceCount() const {
        return static_cast<std::uint32_t>(document.cpool.namespaces.size() - 1);
    }
    std::uint32_t nsSetCount() const {
        return static_cast<std::uint32_t>(document.cpool.nsSets.size() - 1);
    }
    std::uint32_t multinameCount() const {
        return static_cast<std::uint32_t>(document.cpool.multinames.size() - 1);
    }

    bool parseCpool() {
        CPoolModel& cp = document.cpool;
        cp.integers.push_back(0);
        cp.uintegers.push_back(0);
        cp.doubles.push_back(0.0);
        cp.strings.emplace_back();
        cp.namespaces.push_back(CPoolModel::Namespace{0, 0, 0});
        cp.nsSets.push_back(CPoolModel::NsSet{});
        cp.multinames.push_back(CPoolModel::Multiname{});

        std::uint32_t count = 0;

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::int32_t value = 0;
            if (!readS32Var(value)) return false;
            cp.integers.push_back(value);
        }

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t value = 0;
            if (!readU32Var(value)) return false;
            cp.uintegers.push_back(value);
        }

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint8_t* raw = reader_.readBytes(8);
            if (raw == nullptr) {
                record(Issue::DoubleTruncated, reader_.pos(),
                       "double constant " + std::to_string(i) + " needs 8 bytes");
                return false;
            }
            std::uint64_t bits = 0;
            std::memcpy(&bits, raw, 8);
            double value = 0.0;
            std::memcpy(&value, &bits, 8);
            cp.doubles.push_back(value);
        }

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t length = 0;
            if (!readU30(length)) return false;
            const std::uint8_t* raw = reader_.readBytes(length);
            if (raw == nullptr) {
                record(Issue::StringTruncated, reader_.pos(),
                       "string " + std::to_string(i) + " length=" +
                       std::to_string(length) + " exceeds ABC end");
                return false;
            }
            cp.strings.emplace_back(reinterpret_cast<const char*>(raw), length);
        }

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t offset = reader_.pos();
            std::uint8_t kind = 0;
            if (!reader_.readU8(kind)) {
                record(Issue::AbcTruncated, offset, "namespace kind byte");
                return false;
            }
            std::uint32_t name = 0;
            if (!readU30(name)) return false;
            if (!knownNamespaceKind(kind)) {
                record(Issue::NamespaceKindInvalid, offset,
                       "namespace kind 0x" + hexByte(kind));
            }
            checkRef(name, stringCount(), Issue::NamespaceRefOutOfRange, offset,
                     "namespace_info.name");
            cp.namespaces.push_back(CPoolModel::Namespace{kind, name, offset});
        }

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t offset = reader_.pos();
            std::uint32_t memberCount = 0;
            if (!readU30(memberCount)) return false;
            if (memberCount > options_.maxPoolEntries) {
                record(Issue::NsSetTruncated, offset, "ns_set count too large");
                return false;
            }
            CPoolModel::NsSet set;
            for (std::uint32_t j = 0; j < memberCount; ++j) {
                std::uint32_t nsIndex = 0;
                if (!readU30(nsIndex)) return false;
                checkRef(nsIndex, namespaceCount(), Issue::NsSetRefOutOfRange,
                         offset, "ns_set_info.namespace");
                set.namespaces.push_back(nsIndex);
            }
            cp.nsSets.push_back(std::move(set));
        }

        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (!parseMultiname()) return false;
        }

        // Deferred validation for TypeName parameter/base references, which
        // may point at any multiname pool entry.
        for (std::uint32_t i = 1; i < multinameCount() + 1; ++i) {
            const CPoolModel::Multiname& mn = cp.multinames[i];
            if (mn.kind == kMnTypeName) {
                checkRef(mn.baseType, multinameCount(), Issue::MultinameRefOutOfRange,
                         mn.offset, "TypeName.base_type");
                for (std::uint32_t parameter : mn.params) {
                    checkRef(parameter, multinameCount(), Issue::MultinameRefOutOfRange,
                             mn.offset, "TypeName.param");
                }
            }
        }
        return true;
    }

    bool parseMultiname() {
        CPoolModel& cp = document.cpool;
        const std::size_t offset = reader_.pos();
        std::uint8_t kind = 0;
        if (!reader_.readU8(kind)) {
            record(Issue::AbcTruncated, offset, "multiname kind byte");
            return false;
        }
        CPoolModel::Multiname mn;
        mn.kind = kind;
        mn.offset = offset;

        switch (kind) {
        case kMnQName:
        case kMnQNameA:
            if (!readU30(mn.ns)) return false;
            if (!readU30(mn.name)) return false;
            checkRef(mn.ns, namespaceCount(), Issue::MultinameRefOutOfRange, offset,
                     "QName.ns");
            checkRef(mn.name, stringCount(), Issue::MultinameRefOutOfRange, offset,
                     "QName.name");
            break;
        case kMnRTQName:
        case kMnRTQNameA:
            if (!readU30(mn.name)) return false;
            checkRef(mn.name, stringCount(), Issue::MultinameRefOutOfRange, offset,
                     "RTQName.name");
            break;
        case kMnRTQNameL:
        case kMnRTQNameLA:
            break;
        case kMnMultiname:
        case kMnMultinameA:
            if (!readU30(mn.name)) return false;
            if (!readU30(mn.nsSet)) return false;
            checkRef(mn.name, stringCount(), Issue::MultinameRefOutOfRange, offset,
                     "Multiname.name");
            checkRef(mn.nsSet, nsSetCount(), Issue::MultinameRefOutOfRange, offset,
                     "Multiname.ns_set");
            break;
        case kMnMultinameL:
        case kMnMultinameLA:
            if (!readU30(mn.nsSet)) return false;
            checkRef(mn.nsSet, nsSetCount(), Issue::MultinameRefOutOfRange, offset,
                     "MultinameL.ns_set");
            break;
        case kMnTypeName: {
            if (!readU30(mn.baseType)) return false;
            std::uint32_t parameterCount = 0;
            if (!readU30(parameterCount)) return false;
            if (parameterCount > options_.maxPoolEntries) {
                record(Issue::MultinameKindInvalid, offset, "TypeName parameter count too large");
                return false;
            }
            for (std::uint32_t i = 0; i < parameterCount; ++i) {
                std::uint32_t parameter = 0;
                if (!readU30(parameter)) return false;
                mn.params.push_back(parameter);
            }
            break;
        }
        default:
            record(Issue::MultinameKindInvalid, offset,
                   "unknown multiname kind 0x" + hexByte(kind));
            return false;
        }
        cp.multinames.push_back(std::move(mn));
        return true;
    }

    bool parseOptionalValues(std::vector<MethodModel::Optional>& optional) {
        std::uint32_t count = 0;
        if (!readU30(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            MethodModel::Optional item;
            if (!readU30(item.value)) return false;
            if (!reader_.readU8(item.kind)) {
                record(Issue::MethodTruncated, reader_.pos(), "optional value kind");
                return false;
            }
            std::uint32_t poolCount = 0;
            if (constantPoolSizeForKind(item.kind, document.cpool, poolCount) &&
                item.value > poolCount) {
                record(Issue::ConstantRefOutOfRange, reader_.pos(),
                       "optional default kind=0x" + hexByte(item.kind) +
                       " index=" + std::to_string(item.value) +
                       " pool_count=" + std::to_string(poolCount));
            }
            optional.push_back(item);
        }
        return true;
    }

    bool parseMethods() {
        std::uint32_t count = 0;
        if (!readCount(count)) return false;
        document.methods.reserve(std::min<std::size_t>(count, options_.maxPoolEntries));
        for (std::uint32_t i = 0; i < count; ++i) {
            MethodModel method;
            method.offset = reader_.pos();
            if (!readU30(method.paramCount)) return false;
            if (!readU30(method.returnType)) return false;
            checkRef(method.returnType, multinameCount(), Issue::MultinameRefOutOfRange,
                     method.offset, "method.return_type");
            for (std::uint32_t p = 0; p < method.paramCount; ++p) {
                std::uint32_t type = 0;
                if (!readU30(type)) return false;
                method.paramTypes.push_back(type);
                checkRef(type, multinameCount(), Issue::MultinameRefOutOfRange,
                         method.offset, "method.param_type");
            }
            if (!readU30(method.name)) return false;
            checkRef(method.name, stringCount(), Issue::StringRefOutOfRange,
                     method.offset, "method.name");
            if (!reader_.readU8(method.flags)) {
                record(Issue::MethodTruncated, method.offset, "method flags byte");
                return false;
            }
            if ((method.flags & 0x08u) != 0) {
                if (!parseOptionalValues(method.optional)) return false;
            }
            if ((method.flags & 0x80u) != 0) {
                for (std::uint32_t p = 0; p < method.paramCount; ++p) {
                    std::uint32_t name = 0;
                    if (!readU30(name)) return false;
                    method.paramNames.push_back(name);
                    checkRef(name, stringCount(), Issue::StringRefOutOfRange,
                             method.offset, "method.param_name");
                }
            }
            document.methods.push_back(std::move(method));
        }
        return true;
    }

    bool parseMetadata() {
        std::uint32_t count = 0;
        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t offset = reader_.pos();
            std::uint32_t name = 0;
            if (!readU30(name)) return false;
            checkRef(name, stringCount(), Issue::StringRefOutOfRange, offset,
                     "metadata.name");
            std::uint32_t itemCount = 0;
            if (!readU30(itemCount)) return false;
            for (std::uint32_t j = 0; j < itemCount; ++j) {
                std::uint32_t key = 0;
                std::uint32_t value = 0;
                if (!readU30(key) || !readU30(value)) {
                    record(Issue::MetadataTruncated, offset, "metadata item pair");
                    return false;
                }
                checkRef(key, stringCount(), Issue::StringRefOutOfRange, offset,
                         "metadata.key");
                checkRef(value, stringCount(), Issue::StringRefOutOfRange, offset,
                         "metadata.value");
            }
        }
        return true;
    }

    bool parseTraits(std::uint32_t count, std::vector<TraitModel>& traits) {
        for (std::uint32_t i = 0; i < count; ++i) {
            TraitModel trait;
            const std::size_t offset = reader_.pos();
            if (!readU30(trait.name)) return false;
            checkRef(trait.name, multinameCount(), Issue::MultinameRefOutOfRange,
                     offset, "trait.name");
            if (!reader_.readU8(trait.kind)) {
                record(Issue::TraitTruncated, offset, "trait kind byte");
                return false;
            }
            const std::uint8_t shape = static_cast<std::uint8_t>(trait.kind & 0x0F);
            switch (shape) {
            case 0x00: // Trait_Slot
            case 0x06: // Trait_Const
                if (!readU30(trait.slotId)) return false;
                if (!readU30(trait.typeName)) return false;
                checkRef(trait.typeName, multinameCount(), Issue::MultinameRefOutOfRange,
                         offset, "trait.type_name");
                if (!readU30(trait.vindex)) return false;
                if (!reader_.readU8(trait.vkind)) {
                    record(Issue::TraitTruncated, offset, "trait default kind");
                    return false;
                }
                if (trait.vindex != 0) {
                    std::uint32_t poolCount = 0;
                    if (constantPoolSizeForKind(trait.vkind, document.cpool, poolCount) &&
                        trait.vindex > poolCount) {
                        record(Issue::ConstantRefOutOfRange, offset,
                               "trait default kind=0x" + hexByte(trait.vkind) +
                               " index=" + std::to_string(trait.vindex) +
                               " pool_count=" + std::to_string(poolCount));
                    }
                }
                break;
            case 0x01: // Trait_Method
            case 0x02: // Trait_Getter
            case 0x03: // Trait_Setter
                if (!readU30(trait.dispId)) return false;
                if (!readU30(trait.refIndex)) return false;
                if (trait.refIndex >= document.methods.size()) {
                    record(Issue::TraitRefOutOfRange, offset,
                           "trait method index=" + std::to_string(trait.refIndex) +
                           " method_count=" + std::to_string(document.methods.size()));
                }
                break;
            case 0x04: // Trait_Class
                if (!readU30(trait.slotId)) return false;
                if (!readU30(trait.refIndex)) return false;
                if (trait.refIndex >= classCountKnown_) {
                    record(Issue::TraitRefOutOfRange, offset,
                           "trait class index=" + std::to_string(trait.refIndex) +
                           " class_count=" + std::to_string(classCountKnown_));
                }
                break;
            case 0x05: // Trait_Function
                if (!readU30(trait.slotId)) return false;
                if (!readU30(trait.refIndex)) return false;
                if (trait.refIndex >= document.methods.size()) {
                    record(Issue::TraitRefOutOfRange, offset,
                           "trait function method index=" + std::to_string(trait.refIndex) +
                           " method_count=" + std::to_string(document.methods.size()));
                }
                break;
            default:
                record(Issue::TraitKindInvalid, offset,
                       "trait kind low nibble 0x" + hexByte(shape) +
                       " (raw kind=0x" + hexByte(trait.kind) + ")");
                return false;
            }
            traits.push_back(std::move(trait));
        }
        return true;
    }

    std::uint32_t classCountKnown_ = 0;

    bool parseInstancesAndClasses() {
        std::uint32_t classCount = 0;
        if (!readCount(classCount)) return false;
        classCountKnown_ = classCount;
        document.instances.reserve(std::min<std::size_t>(classCount, options_.maxPoolEntries));

        for (std::uint32_t i = 0; i < classCount; ++i) {
            InstanceModel instance;
            instance.offset = reader_.pos();
            if (!readU30(instance.name)) return false;
            checkRef(instance.name, multinameCount(), Issue::MultinameRefOutOfRange,
                     instance.offset, "instance.name");
            if (!readU30(instance.superName)) return false;
            checkRef(instance.superName, multinameCount(), Issue::MultinameRefOutOfRange,
                     instance.offset, "instance.super_name");
            if (!reader_.readU8(instance.flags)) {
                record(Issue::InstanceTruncated, instance.offset, "instance flags");
                return false;
            }
            if ((instance.flags & 0x08u) != 0) {
                if (!readU30(instance.protectedNs)) return false;
                checkRef(instance.protectedNs, namespaceCount(),
                         Issue::NamespaceRefOutOfRange, instance.offset,
                         "instance.protected_ns");
            }
            std::uint32_t interfaceCount = 0;
            if (!readU30(interfaceCount)) return false;
            for (std::uint32_t j = 0; j < interfaceCount; ++j) {
                std::uint32_t interfaceName = 0;
                if (!readU30(interfaceName)) return false;
                instance.interfaces.push_back(interfaceName);
                checkRef(interfaceName, multinameCount(), Issue::MultinameRefOutOfRange,
                         instance.offset, "instance.interface");
            }
            if (!readU30(instance.iinit)) return false;
            if (instance.iinit >= document.methods.size()) {
                record(Issue::MethodIndexRefOutOfRange, instance.offset,
                       "instance.iinit method index=" + std::to_string(instance.iinit) +
                       " method_count=" + std::to_string(document.methods.size()));
            }
            std::uint32_t traitCount = 0;
            if (!readU30(traitCount)) return false;
            if (!parseTraits(traitCount, instance.traits)) return false;
            document.instances.push_back(std::move(instance));
        }

        document.classes.reserve(std::min<std::size_t>(classCount, options_.maxPoolEntries));
        for (std::uint32_t i = 0; i < classCount; ++i) {
            ClassModel clazz;
            clazz.offset = reader_.pos();
            if (!readU30(clazz.cinit)) return false;
            if (clazz.cinit >= document.methods.size()) {
                record(Issue::MethodIndexRefOutOfRange, clazz.offset,
                       "class.cinit method index=" + std::to_string(clazz.cinit) +
                       " method_count=" + std::to_string(document.methods.size()));
            }
            std::uint32_t traitCount = 0;
            if (!readU30(traitCount)) return false;
            if (!parseTraits(traitCount, clazz.traits)) return false;
            document.classes.push_back(std::move(clazz));
        }
        return true;
    }

    bool parseScripts() {
        std::uint32_t count = 0;
        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            ScriptModel script;
            script.offset = reader_.pos();
            if (!readU30(script.init)) return false;
            if (script.init >= document.methods.size()) {
                record(Issue::MethodIndexRefOutOfRange, script.offset,
                       "script.init method index=" + std::to_string(script.init) +
                       " method_count=" + std::to_string(document.methods.size()));
            }
            std::uint32_t traitCount = 0;
            if (!readU30(traitCount)) return false;
            if (!parseTraits(traitCount, script.traits)) return false;
            document.scripts.push_back(std::move(script));
        }
        return true;
    }

    bool parseBodies() {
        std::uint32_t count = 0;
        if (!readCount(count)) return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            BodyModel body;
            body.offset = reader_.pos();
            if (!readU30(body.methodIndex)) return false;
            if (body.methodIndex >= document.methods.size()) {
                record(Issue::MethodIndexRefOutOfRange, body.offset,
                       "body.method index=" + std::to_string(body.methodIndex) +
                       " method_count=" + std::to_string(document.methods.size()));
            }
            if (!readU30(body.maxStack)) return false;
            if (!readU30(body.localCount)) return false;
            if (!readU30(body.initScopeDepth)) return false;
            if (!readU30(body.maxScopeDepth)) return false;
            std::uint32_t codeLength = 0;
            if (!readU30(codeLength)) return false;
            body.codeOffset = reader_.pos();
            const std::uint8_t* code = reader_.readBytes(codeLength);
            if (code == nullptr) {
                record(Issue::CodeTruncated, body.offset,
                       "code_length=" + std::to_string(codeLength) +
                       " exceeds remaining ABC bytes");
                return false;
            }
            body.code.assign(code, code + codeLength);

            std::uint32_t exceptionCount = 0;
            if (!readU30(exceptionCount)) return false;
            if (exceptionCount > options_.maxPoolEntries) {
                record(Issue::ExceptionTableTruncated, body.offset,
                       "exception count too large");
                return false;
            }
            for (std::uint32_t e = 0; e < exceptionCount; ++e) {
                ExceptionModel exception;
                if (!readU30(exception.from) || !readU30(exception.to) ||
                    !readU30(exception.target) || !readU30(exception.excType) ||
                    !readU30(exception.varName)) {
                    record(Issue::ExceptionTableTruncated, body.offset,
                           "exception_info " + std::to_string(e));
                    return false;
                }
                checkRef(exception.excType, multinameCount(),
                         Issue::MultinameRefOutOfRange, body.offset,
                         "exception.exc_type");
                checkRef(exception.varName, multinameCount(),
                         Issue::MultinameRefOutOfRange, body.offset,
                         "exception.var_name");
                body.exceptions.push_back(exception);
            }

            std::uint32_t traitCount = 0;
            if (!readU30(traitCount)) return false;
            if (!parseTraits(traitCount, body.traits)) return false;

            if (options_.verifyBytecode) {
                verifyBody(body, document.cpool,
                           static_cast<std::uint32_t>(document.methods.size()),
                           static_cast<std::uint32_t>(document.classes.size()),
                           options_, findings);
            }
            document.bodies.push_back(std::move(body));
        }
        return true;
    }

    // Resolve a multiname to a stable fully-qualified string key used for the
    // inheritance cycle analysis.
    std::string multinameKey(std::uint32_t index) const {
        const CPoolModel& cp = document.cpool;
        if (index == 0 || index >= cp.multinames.size()) return "";
        const CPoolModel::Multiname& mn = cp.multinames[index];
        auto stringAt = [&](std::uint32_t stringIndex) -> std::string {
            if (stringIndex == 0 || stringIndex >= cp.strings.size()) return "";
            return cp.strings[stringIndex];
        };
        auto namespaceNameAt = [&](std::uint32_t namespaceIndex) -> std::string {
            if (namespaceIndex == 0 || namespaceIndex >= cp.namespaces.size()) return "";
            return stringAt(cp.namespaces[namespaceIndex].name);
        };
        switch (mn.kind) {
        case kMnQName:
        case kMnQNameA:
            return "Q:" + namespaceNameAt(mn.ns) + "|" + stringAt(mn.name);
        case kMnRTQName:
        case kMnRTQNameA:
            return "RTQ:" + stringAt(mn.name);
        case kMnMultiname:
        case kMnMultinameA:
            return "M:" + stringAt(mn.name) + "#ns" + std::to_string(mn.nsSet);
        case kMnMultinameL:
        case kMnMultinameLA:
            return "ML#ns" + std::to_string(mn.nsSet);
        case kMnRTQNameL:
        case kMnRTQNameLA:
            return "RTQL";
        case kMnTypeName:
            return "T:" + std::to_string(mn.baseType);
        default:
            return "K" + std::to_string(mn.kind) + ":" + std::to_string(index);
        }
    }

    void detectSuperCycles() {
        std::unordered_map<std::string, std::uint32_t> keyToInstance;
        keyToInstance.reserve(document.instances.size() * 2 + 1);
        for (std::uint32_t i = 0; i < document.instances.size(); ++i) {
            std::string key = multinameKey(document.instances[i].name);
            if (!key.empty()) keyToInstance.emplace(key, i);
        }

        for (std::uint32_t start = 0; start < document.instances.size(); ++start) {
            std::set<std::uint32_t> visited;
            std::uint32_t current = start;
            bool cycle = false;
            std::string chain;
            while (true) {
                if (!visited.insert(current).second) {
                    cycle = true;
                    break;
                }
                if (!chain.empty()) chain += " -> ";
                chain += std::to_string(current);
                const std::string superKey =
                    multinameKey(document.instances[current].superName);
                auto it = keyToInstance.find(superKey);
                if (it == keyToInstance.end()) break;
                current = it->second;
            }
            if (cycle) {
                const InstanceModel& instance = document.instances[start];
                record(Issue::SuperChainCycle, instance.offset,
                       "super_name chain from instance " + std::to_string(start) +
                       " loops (chain: " + chain + ")");
            }
        }
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Public ABC entry points
// ---------------------------------------------------------------------------

AuditReport auditAbc(const std::uint8_t* data, std::size_t size,
                     const AuditOptions& options) {
    AuditReport report;
    if (data == nullptr || size == 0) {
        report.findings.push_back(makeFinding(Issue::AbcHeaderTruncated, 0,
                                               "empty ABC input"));
        report.clean = false;
        return report;
    }
    AbcParser parser(data, size, options);
    parser.run();

    AbcBlockResult block;
    block.document = std::move(parser.document);
    block.findings = std::move(parser.findings);
    report.findings = block.findings;
    report.blocks.push_back(std::move(block));
    dedupeFindings(report.findings);
    report.clean = report.findings.empty();
    return report;
}

AuditReport auditAbc(const std::vector<std::uint8_t>& bytes,
                     const AuditOptions& options) {
    return auditAbc(bytes.data(), bytes.size(), options);
}

// ---------------------------------------------------------------------------
// SWF container auditing
// ---------------------------------------------------------------------------

namespace {

std::uint16_t readU16LeRaw(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t readU32LeRaw(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

// Parse the bit-packed RECT immediately following the 8-byte SWF header.
// Returns the absolute offset of the first tag byte, or 0 on failure.
std::size_t parseRect(const std::uint8_t* data, std::size_t size,
                      std::vector<Finding>& findings) {
    if (size < 8 + 1) {
        findings.push_back(makeFinding(Issue::RectTruncated, 8,
                                        "no byte available for RECT Nbits"));
        return 0;
    }
    std::size_t bitPos = 0; // relative to data+8
    const std::uint8_t* rect = data + 8;
    const std::size_t rectBytesAvailable = size - 8;

    auto readBits = [&](std::uint32_t count, std::uint32_t& out) -> bool {
        if (bitPos + count > rectBytesAvailable * 8) return false;
        std::uint32_t value = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::size_t absoluteBit = bitPos + i;
            std::uint8_t bit =
                static_cast<std::uint8_t>((rect[absoluteBit / 8] >>
                                           (7 - (absoluteBit % 8))) & 1u);
            value = (value << 1) | bit;
        }
        bitPos += count;
        out = value;
        return true;
    };

    std::uint32_t nbits = 0;
    if (!readBits(5, nbits)) {
        findings.push_back(makeFinding(Issue::RectTruncated, 8,
                                        "cannot read RECT Nbits"));
        return 0;
    }
    for (int field = 0; field < 4; ++field) {
        std::uint32_t raw = 0;
        if (nbits == 0) continue;
        if (!readBits(nbits, raw)) {
            findings.push_back(makeFinding(Issue::RectTruncated, 8,
                                           "RECT signed field " +
                                           std::to_string(field) + " truncated"));
            return 0;
        }
        // Sign-extend the two's-complement field (validated for framing; the
        // RECT coordinates are not needed by the security audit).
        if ((raw & (1u << (nbits - 1))) != 0) {
            const std::int32_t signedValue =
                static_cast<std::int32_t>(raw | (~((std::uint32_t(1) << nbits) - 1)));
            (void)signedValue;
        }
    }
    std::size_t rectTotalBytes = (5 + 4 * nbits + 7) / 8;
    if (rectTotalBytes > rectBytesAvailable) {
        findings.push_back(makeFinding(Issue::RectTruncated, 8,
                                        "RECT needs " +
                                        std::to_string(rectTotalBytes) +
                                        " bytes but only " +
                                        std::to_string(rectBytesAvailable) +
                                        " remain"));
        return 0;
    }
    return 8 + rectTotalBytes;
}

AuditReport auditSwfImpl(const std::uint8_t* data, std::size_t size,
                          const AuditOptions& options) {
    AuditReport report;
    if (data == nullptr || size < 8) {
        report.findings.push_back(makeFinding(Issue::SwfTooShort, 0,
                                               "SWF input size=" +
                                               std::to_string(size) +
                                               " < header size 8"));
        report.clean = false;
        return report;
    }

    if (std::memcmp(data, kSwfSignatureFws, 3) != 0) {
        if (data[0] == 'C' && data[1] == 'W' && data[2] == 'S') {
            report.findings.push_back(makeFinding(Issue::SwfCompressed, 0,
                                                   "signature CWS (zlib compressed); "
                                                   "decompress the stream and re-audit"));
        } else if (data[0] == 'Z' && data[1] == 'W' && data[2] == 'S') {
            report.findings.push_back(makeFinding(Issue::SwfCompressed, 0,
                                                   "signature ZWS (LZMA compressed); "
                                                   "decompress the stream and re-audit"));
        } else {
            report.findings.push_back(makeFinding(Issue::SwfBadSignature, 0,
                                                   "expected FWS, got 0x" +
                                                   hexByte(data[0]) +
                                                   hexByte(data[1]) +
                                                   hexByte(data[2])));
        }
        report.clean = false;
        return report;
    }

    const std::uint8_t version = data[3];
    const std::uint32_t declaredLength = readU32LeRaw(data + 4);
    (void)version;

    std::size_t scanEnd = size;
    if (declaredLength < 8) {
        report.findings.push_back(makeFinding(Issue::SwfLengthMismatch, 4,
                                               "declared FileLength=" +
                                               std::to_string(declaredLength) +
                                               " is below 8"));
        report.clean = false;
        return report;
    }
    if (declaredLength > size) {
        report.findings.push_back(makeFinding(Issue::SwfLengthMismatch, 4,
                                               "declared FileLength=" +
                                               std::to_string(declaredLength) +
                                               " exceeds available size=" +
                                               std::to_string(size)));
        scanEnd = size;
    } else if (declaredLength != size) {
        report.findings.push_back(makeFinding(Issue::SwfLengthMismatch, 4,
                                               "declared FileLength=" +
                                               std::to_string(declaredLength) +
                                               " differs from stream size=" +
                                               std::to_string(size) +
                                               " (trailing bytes?)"));
        scanEnd = declaredLength;
    }

    std::vector<Finding> containerFindings;
    std::size_t position = parseRect(data, scanEnd, containerFindings);
    for (Finding& finding : containerFindings) {
        report.findings.push_back(std::move(finding));
    }
    if (position == 0) {
        dedupeFindings(report.findings);
        report.clean = false;
        return report;
    }

    std::uint32_t tagIndex = 0;
    while (position < scanEnd) {
        if (tagIndex >= options.maxTags) {
            report.findings.push_back(makeFinding(Issue::TagCountLimit, position,
                                                   "more than " +
                                                   std::to_string(options.maxTags) +
                                                   " tags"));
            break;
        }
        if (scanEnd - position < 2) {
            report.findings.push_back(makeFinding(Issue::TagHeaderTruncated, position,
                                                   "need 2-byte tag header"));
            break;
        }
        const std::uint16_t header = readU16LeRaw(data + position);
        const std::uint16_t tagType = static_cast<std::uint16_t>(header >> 6);
        std::uint32_t tagLength = static_cast<std::uint32_t>(header & 0x003Fu);
        std::size_t headerSize = 2;
        position += 2;

        if (tagLength == 0x3Fu) {
            if (scanEnd - position < 4) {
                report.findings.push_back(
                    makeFinding(Issue::TagLongLengthTruncated, position,
                                 "long tag length field needs 4 bytes"));
                break;
            }
            tagLength = readU32LeRaw(data + position);
            headerSize = 6;
            position += 4;
        }
        (void)headerSize;

        if (tagLength > scanEnd - position) {
            report.findings.push_back(makeFinding(Issue::TagBodyTruncated, position,
                                                   "tag type=" + std::to_string(tagType) +
                                                   " claims length=" +
                                                   std::to_string(tagLength) +
                                                   " but only " +
                                                   std::to_string(scanEnd - position) +
                                                   " body bytes remain"));
            break;
        }

        const std::size_t bodyStart = position;
        const std::size_t bodyEnd = position + tagLength;

        if (tagType == kTagDoAbc) {
            AbcBlockResult block;
            block.tagIndex = tagIndex;
            block.swfOffset = bodyStart;

            if (tagLength < 4) {
                report.findings.push_back(makeFinding(
                    Issue::DoabcFlagsTruncated, bodyStart,
                    "DoABC tag length=" + std::to_string(tagLength) + " < 4 flags bytes"));
            } else {
                const std::uint32_t flags = readU32LeRaw(data + bodyStart);
                (void)flags;
                std::size_t nameStart = bodyStart + 4;
                std::size_t nul = nameStart;
                while (nul < bodyEnd && data[nul] != 0) ++nul;
                if (nul >= bodyEnd) {
                    report.findings.push_back(makeFinding(
                        Issue::DoabcNameUnterminated, nameStart,
                        "DoABC name has no NUL terminator within tag body"));
                } else {
                    block.name.assign(reinterpret_cast<const char*>(data + nameStart),
                                       nul - nameStart);
                    const std::size_t abcStart = nul + 1;
                    const std::size_t abcLength = bodyEnd - abcStart;
                    block.swfOffset = abcStart;
                    if (abcLength == 0) {
                        report.findings.push_back(makeFinding(
                            Issue::DoabcPayloadEmpty, abcStart,
                            "DoABC tag has an empty ABC payload"));
                    } else {
                        AbcParser parser(data + abcStart, abcLength, options);
                        parser.run();
                        block.document = std::move(parser.document);
                        for (Finding& abcFinding : parser.findings) {
                            Finding mapped = abcFinding;
                            mapped.swfOffset = abcStart + abcFinding.abcOffset;
                            mapped.tagIndex = tagIndex;
                            block.findings.push_back(abcFinding);
                            report.findings.push_back(std::move(mapped));
                        }
                    }
                }
            }
            report.blocks.push_back(std::move(block));
        }

        position = bodyEnd;
        ++tagIndex;
        if (tagType == 0) break; // End tag
    }

    dedupeFindings(report.findings);
    report.clean = report.findings.empty();
    return report;
}

} // namespace

AuditReport auditSwf(const std::uint8_t* data, std::size_t size,
                     const AuditOptions& options) {
    return auditSwfImpl(data, size, options);
}

AuditReport auditSwf(const std::vector<std::uint8_t>& bytes,
                     const AuditOptions& options) {
    return auditSwfImpl(bytes.data(), bytes.size(), options);
}

bool auditSwfFile(const std::string& path, AuditReport& report,
                  const AuditOptions& options) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const std::streamoff length = file.tellg();
    if (length < 0) return false;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), length)) return false;
    report = auditSwf(bytes, options);
    return true;
}

} // namespace swf_abc
