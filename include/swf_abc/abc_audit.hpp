// SPDX-License-Identifier: MIT
//
// swf_abc_audit - zero-dependency C++17 static auditor for uncompressed SWF
// (FWS) and decompressed SWF byte streams, with deep AVM2/ABC structural and
// bytecode verification.
//
// The library is intentionally header + compiled source and uses only the
// C++17 standard library.  It never executes the scanned bytecode.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace swf_abc {

// Stable, machine-readable issue codes.  New codes may be appended but never
// renumbered, so downstream host tools and tests can rely on them.
enum class Issue : int {
    Ok = 0,

    // ---- SWF container layer -------------------------------------------
    SwfTooShort = 100,          // fewer than the 8-byte SWF header
    SwfBadSignature = 101,      // signature is neither FWS nor a known compression
    SwfCompressed = 102,       // CWS/ZWS stream: caller must decompress first
    SwfLengthMismatch = 103,    // declared little-endian file length inconsistent
    RectTruncated = 104,        // RECT bit structure runs past end of stream
    RectInvalid = 105,          // RECT Nbits field out of supported range
    TagHeaderTruncated = 110,   // short/long tag header incomplete
    TagLongLengthTruncated = 111,
    TagBodyTruncated = 112,     // tag claims more body bytes than available
    TagCountLimit = 113,        // safety limit on scanned tags reached
    DoabcFlagsTruncated = 120,  // DoABC tag shorter than its 4 flag bytes
    DoabcNameUnterminated = 121,// DoABC NUL-terminated name has no terminator
    DoabcPayloadEmpty = 122,     // DoABC carries no ABC bytes

    // ---- ABC / constant pool layer -------------------------------------
    AbcHeaderTruncated = 200,
    Leb128TooManyBytes = 201,   // integer encoding needs a 6th byte
    Leb128Overflow = 202,       // value does not fit u30/u32/s32 width
    Leb128NonCanonical = 203,    // redundant leading zero LEB128 group
    AbcTruncated = 204,         // generic ABC record runs past ABC end
    AbcCountLimit = 205,        // attacker-sized count exceeds safety cap
    StringTruncated = 210,
    DoubleTruncated = 211,
    NamespaceKindInvalid = 212,
    NamespaceRefOutOfRange = 213,
    NsSetTruncated = 214,
    NsSetRefOutOfRange = 215,
    MultinameKindInvalid = 216,
    MultinameRefOutOfRange = 217,
    MethodTruncated = 220,
    MethodIndexRefOutOfRange = 221, // 0-based method/class/script reference
    MetadataTruncated = 222,
    InstanceTruncated = 223,
    ClassTruncated = 224,
    ScriptTruncated = 225,
    BodyTruncated = 226,
    TraitTruncated = 227,
    TraitKindInvalid = 228,
    ConstantRefOutOfRange = 229,    // optional/default constant pool index
    SuperChainCycle = 230,          // instance super_name inheritance cycle
    StringRefOutOfRange = 231,       // string-pool index reference invalid
    TraitRefOutOfRange = 232,        // trait method/class/function reference invalid

    // ---- Exception tables ----------------------------------------------
    ExceptionTableTruncated = 240,
    ExceptionRangeInvalid = 241,    // from < to <= code_len violated
    ExceptionTargetNotBoundary = 242,

    // ---- Bytecode layer --------------------------------------------------
    CodeTruncated = 300,
    OpcodeIllegal = 301,            // unknown/undefined opcode byte
    InstructionTruncated = 302,    // operands run past code end
    LookupswitchTruncated = 303,
    BranchTargetOutOfCode = 304,
    BranchTargetNotInstructionStart = 305, // s24 target lands mid-instruction
    StackUnderflow = 310,
    StackOverflowMaxStack = 311,
    ScopeUnderflow = 312,
    ScopeOverflowMaxDepth = 313,
    LocalSlotOutOfRange = 314,
    InstructionPoolIndexOutOfRange = 315,
    AnalysisStateLimit = 316       // path-state cap hit (analysis bounded)
};

const char* issueName(Issue issue);
const char* issueMessage(Issue issue);

// Canonical SWF / AVM2 wire constants used by the auditor and useful to host
// tools that build or inspect test streams.
namespace wire {
constexpr std::uint8_t kSwfSignatureFws[3] = {'F', 'W', 'S'};
constexpr std::uint16_t kTagDoAbc = 82; // DoABC (ActionScript 3 bytecode)

// Multiname kind tags (cpool multiname_info.kind).
constexpr std::uint8_t kMnQName = 0x07;
constexpr std::uint8_t kMnMultiname = 0x09;
constexpr std::uint8_t kMnQNameA = 0x0D;
constexpr std::uint8_t kMnMultinameA = 0x0E;
constexpr std::uint8_t kMnRTQName = 0x0F;
constexpr std::uint8_t kMnRTQNameA = 0x10;
constexpr std::uint8_t kMnRTQNameL = 0x11;
constexpr std::uint8_t kMnRTQNameLA = 0x12;
constexpr std::uint8_t kMnMultinameL = 0x1B;
constexpr std::uint8_t kMnMultinameLA = 0x1C;
constexpr std::uint8_t kMnTypeName = 0x1D;

// Namespace kind tags (namespace_info.kind).
constexpr std::uint8_t kNsNamespace = 0x01;
constexpr std::uint8_t kNsPackage = 0x05;
constexpr std::uint8_t kNsPackageInternal = 0x16;
constexpr std::uint8_t kNsProtected = 0x17;
constexpr std::uint8_t kNsExplicit = 0x18;
constexpr std::uint8_t kNsStaticProtected = 0x19;
constexpr std::uint8_t kNsPrivate = 0x1A;

// Core AVM2 opcodes (values are the wire opcode bytes).
namespace op {
constexpr std::uint8_t BKPT = 0x00;
constexpr std::uint8_t NOP = 0x01;
constexpr std::uint8_t THROW = 0x02;
constexpr std::uint8_t GETSUPER = 0x03;
constexpr std::uint8_t SETSUPER = 0x04;
constexpr std::uint8_t DXNS = 0x05;
constexpr std::uint8_t DXNS2 = 0x06;
constexpr std::uint8_t KILL = 0x07;
constexpr std::uint8_t LABEL = 0x08;
constexpr std::uint8_t IFNLT = 0x0C;
constexpr std::uint8_t IFNLE = 0x0D;
constexpr std::uint8_t IFNGT = 0x0E;
constexpr std::uint8_t IFNGE = 0x0F;
constexpr std::uint8_t JUMP = 0x10;
constexpr std::uint8_t IFTRUE = 0x11;
constexpr std::uint8_t IFFALSE = 0x12;
constexpr std::uint8_t IFEQ = 0x13;
constexpr std::uint8_t IFNE = 0x14;
constexpr std::uint8_t IFLT = 0x15;
constexpr std::uint8_t IFLE = 0x16;
constexpr std::uint8_t IFGT = 0x17;
constexpr std::uint8_t IFGE = 0x18;
constexpr std::uint8_t IFSTRICTEQ = 0x19;
constexpr std::uint8_t IFSTRICTNE = 0x1A;
constexpr std::uint8_t LOOKUPSWITCH = 0x1B;
constexpr std::uint8_t PUSHWITH = 0x1C;
constexpr std::uint8_t POPSCOPE = 0x1D;
constexpr std::uint8_t NEXTNAME = 0x1E;
constexpr std::uint8_t HASNEXT = 0x1F;
constexpr std::uint8_t PUSHNULL = 0x20;
constexpr std::uint8_t PUSHUNDEFINED = 0x21;
constexpr std::uint8_t NEXTVALUE = 0x23;
constexpr std::uint8_t PUSHBYTE = 0x24; // operand S8
constexpr std::uint8_t PUSHSHORT = 0x25; // operand S16 LE
constexpr std::uint8_t PUSHTRUE = 0x26;
constexpr std::uint8_t PUSHFALSE = 0x27;
constexpr std::uint8_t POP = 0x29;
constexpr std::uint8_t DUP = 0x2A;
constexpr std::uint8_t SWAP = 0x2B;
constexpr std::uint8_t PUSHSTRING = 0x2C;
constexpr std::uint8_t PUSHINT = 0x2D;
constexpr std::uint8_t PUSHUINT = 0x2E;
constexpr std::uint8_t PUSHDOUBLE = 0x2F;
constexpr std::uint8_t PUSHSCOPE = 0x30;
constexpr std::uint8_t PUSHNAMESPACE = 0x31;
constexpr std::uint8_t HASNEXT2 = 0x32;
constexpr std::uint8_t PUSHDECIMAL = 0x33;
constexpr std::uint8_t NEWFUNCTION = 0x40;
constexpr std::uint8_t CALL = 0x41;
constexpr std::uint8_t CONSTRUCT = 0x42;
constexpr std::uint8_t GETDESCENDANTS = 0x43;
constexpr std::uint8_t NEWCATCH = 0x44;
constexpr std::uint8_t NEWDICT = 0x45;
constexpr std::uint8_t RETURNVOID = 0x47;
constexpr std::uint8_t RETURNVALUE = 0x48;
constexpr std::uint8_t CONSTRUCTSUPER = 0x49;
constexpr std::uint8_t CONSTRUCTPROP = 0x4A;
constexpr std::uint8_t CALLSUPER = 0x4B;
constexpr std::uint8_t CALLPROPLEX = 0x4C;
constexpr std::uint8_t CALLSTATIC = 0x4D;
constexpr std::uint8_t CALLPROPERTY = 0x4E;
constexpr std::uint8_t CALLPROPVOID = 0x4F;
constexpr std::uint8_t CALLMETHOD = 0x50;
constexpr std::uint8_t CALLSUPERVOID = 0x51;
constexpr std::uint8_t NEWOBJECT = 0x55;
constexpr std::uint8_t NEWARRAY = 0x56;
constexpr std::uint8_t NEWACTIVATION = 0x57;
constexpr std::uint8_t NEWCLASS = 0x58;
constexpr std::uint8_t GETLEX = 0x60;
constexpr std::uint8_t SETLEX = 0x61;
constexpr std::uint8_t GETLOCAL = 0x62;
constexpr std::uint8_t SETLOCAL = 0x63;
constexpr std::uint8_t GETGLOBAL = 0x64;
constexpr std::uint8_t SETGLOBAL = 0x65;
constexpr std::uint8_t GETPROPERTY = 0x66;
constexpr std::uint8_t SETPROPERTY = 0x67;
constexpr std::uint8_t INITPROPERTY = 0x68;
constexpr std::uint8_t DELETEPROPERTY = 0x6A;
constexpr std::uint8_t GETSLOT = 0x6C;
constexpr std::uint8_t SETSLOT = 0x6D;
constexpr std::uint8_t GETGLOBALSLOT = 0x6E;
constexpr std::uint8_t SETGLOBALSLOT = 0x6F;
constexpr std::uint8_t GETLOCAL0 = 0xD0;
constexpr std::uint8_t GETLOCAL1 = 0xD1;
constexpr std::uint8_t GETLOCAL2 = 0xD2;
constexpr std::uint8_t GETLOCAL3 = 0xD3;
constexpr std::uint8_t SETLOCAL0 = 0xD4;
constexpr std::uint8_t SETLOCAL1 = 0xD5;
constexpr std::uint8_t SETLOCAL2 = 0xD6;
constexpr std::uint8_t SETLOCAL3 = 0xD7;
constexpr std::uint8_t CONVERT_I = 0x73;
constexpr std::uint8_t CONVERT_U = 0x74;
constexpr std::uint8_t CONVERT_D = 0x75;
constexpr std::uint8_t CONVERT_B = 0x76;
constexpr std::uint8_t CONVERT_O = 0x77;
constexpr std::uint8_t CHECKFILTER = 0x78;
constexpr std::uint8_t COERCE = 0x80;
constexpr std::uint8_t COERCE_B = 0x81;
constexpr std::uint8_t COERCE_A = 0x82;
constexpr std::uint8_t COERCE_I = 0x83;
constexpr std::uint8_t COERCE_D = 0x84;
constexpr std::uint8_t COERCE_S = 0x85;
constexpr std::uint8_t ASTYPE = 0x86;
constexpr std::uint8_t ASTYPELATE = 0x87;
constexpr std::uint8_t COERCE_U = 0x88;
constexpr std::uint8_t COERCE_O = 0x89;
constexpr std::uint8_t TYPEOF = 0x95;
constexpr std::uint8_t BITNOT = 0x97;
constexpr std::uint8_t ADD = 0xA0;
constexpr std::uint8_t SUB = 0xA1;
constexpr std::uint8_t MUL = 0xA2;
constexpr std::uint8_t DIV = 0xA3;
constexpr std::uint8_t MOD = 0xA4;
constexpr std::uint8_t LSHIFT = 0xA5;
constexpr std::uint8_t RSHIFT = 0xA6;
constexpr std::uint8_t URSHIFT = 0xA7;
constexpr std::uint8_t BITAND = 0xA8;
constexpr std::uint8_t BITOR = 0xA9;
constexpr std::uint8_t BITXOR = 0xAA;
constexpr std::uint8_t EQUALS = 0xAB;
constexpr std::uint8_t STRICTEQUALS = 0xAC;
constexpr std::uint8_t LESSTHAN = 0xAD;
constexpr std::uint8_t LESSEQUALS = 0xAE;
constexpr std::uint8_t GREATERTHAN = 0xAF;
constexpr std::uint8_t GREATEREQUALS = 0xB0;
constexpr std::uint8_t INCREMENT = 0xC0;
constexpr std::uint8_t DECREMENT = 0xC1;
constexpr std::uint8_t ADD_I = 0xC5;
constexpr std::uint8_t SUB_I = 0xC6;
constexpr std::uint8_t MUL_I = 0xC7;
constexpr std::uint8_t BKPTLINE = 0xF2;
} // namespace op
} // namespace wire

struct Finding {
    Issue issue = Issue::Ok;
    std::string code;           // stable UPPER_SNAKE_CASE name
    std::string message;        // human readable description (English)
    std::string detail;         // machine-readable context (indices/offsets)
    std::size_t swfOffset = 0;  // absolute offset in the SWF input
    std::size_t abcOffset = 0;  // offset inside the ABC block
    std::uint32_t tagIndex = 0; // ordinal of the containing SWF tag
};

struct AuditOptions {
    // Strict LEB128: reject encodings wider than 5 bytes, values outside the
    // declared width and non-minimal (redundant) encodings.
    bool strictLeb128 = true;
    // Run control-flow boundary checks and abstract stack/scope simulation.
    bool verifyBytecode = true;
    // Safety caps against maliciously large counts / path explosion.
    std::uint32_t maxPoolEntries = 1'000'000;
    std::uint32_t maxTags = 100'000;
    std::size_t maxPathStatesPerBody = 500'000;
};

// ---------------------------------------------------------------------------
// Parsed ABC model (1-based constant-pool vectors keep a dummy at index 0).
// ---------------------------------------------------------------------------

struct CPoolModel {
    std::vector<std::int32_t> integers;        // s32 constants, index 1-based
    std::vector<std::uint32_t> uintegers;       // u32 constants
    std::vector<double> doubles;               // IEEE-754 binary64 LE
    std::vector<std::string> strings;          // UTF-8 string_info

    struct Namespace {
        std::uint8_t kind = 0;
        std::uint32_t name = 0; // string pool index (1-based)
        std::size_t offset = 0; // ABC offset of the record kind byte
    };
    std::vector<Namespace> namespaces;

    struct NsSet {
        std::vector<std::uint32_t> namespaces; // namespace indices (1-based)
    };
    std::vector<NsSet> nsSets;

    struct Multiname {
        std::uint8_t kind = 0;
        std::size_t offset = 0; // ABC offset of the record kind byte
        std::uint32_t ns = 0;       // QName/QNameA namespace index
        std::uint32_t name = 0;     // string index (QName/RTQName/Multiname)
        std::uint32_t nsSet = 0;    // NS set index (Multiname/MultinameL)
        std::uint32_t baseType = 0; // TypeName base multiname
        std::vector<std::uint32_t> params; // TypeName parameter multinames
    };
    std::vector<Multiname> multinames;
};

struct MethodModel {
    std::size_t offset = 0; // ABC offset of the method record start
    std::uint32_t paramCount = 0;
    std::uint32_t returnType = 0; // multiname index, 0 == void/absent
    std::vector<std::uint32_t> paramTypes;
    std::uint32_t name = 0;       // string index
    std::uint8_t flags = 0;

    struct Optional {
        std::uint32_t value = 0; // constant-pool index selected by kind
        std::uint8_t kind = 0;   // constant type tag
    };
    std::vector<Optional> optional;
    std::vector<std::uint32_t> paramNames; // string indices
};

struct TraitModel {
    std::uint32_t name = 0; // multiname index
    std::uint8_t kind = 0;  // raw kind byte (low nibble = shape)
    // Shape-specific fields (meaning depends on kind & 0x0F).
    std::uint32_t slotId = 0;
    std::uint32_t typeName = 0;
    std::uint32_t vindex = 0;
    std::uint8_t vkind = 0;
    std::uint32_t dispId = 0;
    std::uint32_t refIndex = 0; // method/class/function index (0-based)
};

struct InstanceModel {
    std::size_t offset = 0;
    std::uint32_t name = 0;     // multiname index
    std::uint32_t superName = 0;// multiname index
    std::uint8_t flags = 0;
    std::uint32_t protectedNs = 0;
    std::vector<std::uint32_t> interfaces; // multiname indices
    std::uint32_t iinit = 0;    // method index (0-based)
    std::vector<TraitModel> traits;
};

struct ClassModel {
    std::size_t offset = 0;
    std::uint32_t cinit = 0;    // method index (0-based)
    std::vector<TraitModel> traits;
};

struct ScriptModel {
    std::size_t offset = 0;
    std::uint32_t init = 0;     // method index (0-based)
    std::vector<TraitModel> traits;
};

struct ExceptionModel {
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    std::uint32_t target = 0;
    std::uint32_t excType = 0; // multiname index
    std::uint32_t varName = 0; // multiname index
};

struct InstructionModel {
    std::uint32_t offset = 0;  // start offset within code bytes
    std::uint32_t length = 0;  // total encoded length (opcode + operands)
    std::uint8_t opcode = 0;
    std::string mnemonic;
    // Decoded scalar operands in stream order.  U30/U32 values are stored
    // directly; S24 branch offsets are stored sign-extended in operandSigned.
    std::vector<std::uint32_t> operands;
    std::vector<std::int32_t> signedOperands;
    // For branch instructions: resolved absolute code offset(s).  For a plain
    // branch this has one entry; for lookupswitch it holds default + cases.
    std::vector<std::uint32_t> targets;
};

struct BodyModel {
    std::size_t offset = 0;
    std::size_t codeOffset = 0; // ABC offset of the first code byte
    std::uint32_t methodIndex = 0; // 0-based method_info index
    std::uint32_t maxStack = 0;
    std::uint32_t localCount = 0;
    std::uint32_t initScopeDepth = 0;
    std::uint32_t maxScopeDepth = 0;
    std::vector<std::uint8_t> code;
    std::vector<ExceptionModel> exceptions;
    std::vector<InstructionModel> instructions;
    std::vector<TraitModel> traits; // trailing body traits (grammar-required)
};

struct AbcDocument {
    std::uint16_t minorVersion = 0;
    std::uint16_t majorVersion = 0;
    CPoolModel cpool;
    std::vector<MethodModel> methods;
    std::vector<InstanceModel> instances;
    std::vector<ClassModel> classes;
    std::vector<ScriptModel> scripts;
    std::vector<BodyModel> bodies;
    // True when the full ABC record stream was consumed without a fatal
    // framing error (semantic findings may still be present).
    bool structurallyComplete = false;
};

struct AbcBlockResult {
    std::uint32_t tagIndex = 0;
    std::string name;                 // DoABC name string
    std::size_t swfOffset = 0;        // absolute offset of ABC first byte
    AbcDocument document;
    std::vector<Finding> findings;    // ABC-local offsets
};

struct AuditReport {
    bool clean = true;                // true iff findings is empty
    std::vector<Finding> findings;
    std::vector<AbcBlockResult> blocks; // DoABC blocks found in an SWF

    bool has(Issue issue) const;
    std::size_t count(Issue issue) const;
    // First finding matching issue, or nullptr.
    const Finding* find(Issue issue) const;
};

// Audit a raw ABC (ActionScript Bytecode) stream (the bytes inside DoABC).
AuditReport auditAbc(const std::uint8_t* data, std::size_t size,
                     const AuditOptions& options = {});
AuditReport auditAbc(const std::vector<std::uint8_t>& bytes,
                     const AuditOptions& options = {});

// Audit an uncompressed SWF (FWS) stream, or an SWF stream the caller already
// decompressed (which must therefore start with the FWS signature).
AuditReport auditSwf(const std::uint8_t* data, std::size_t size,
                     const AuditOptions& options = {});
AuditReport auditSwf(const std::vector<std::uint8_t>& bytes,
                     const AuditOptions& options = {});

// Read a file and audit it as SWF.  Returns false only for I/O failures;
// structural/security findings are reported through the AuditReport.
bool auditSwfFile(const std::string& path, AuditReport& report,
                  const AuditOptions& options = {});

// Render a finding as a single human-readable line.
std::string formatFinding(const Finding& finding);

} // namespace swf_abc
