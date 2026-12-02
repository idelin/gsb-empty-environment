// Unit tests for swf_abc_audit.  All fixtures are constructed in memory with a
// tiny byte builder so the suite has no external data dependencies.
//
// The five mandated scenarios are exercised end-to-end through auditSwf():
//   1. legal ABC method body
//   2. malformed 6-byte u30 LEB128
//   3. Multiname out-of-range cross-pool index
//   4. s24 branch landing in the middle of an instruction
//   5. operand-stack underflow sequence

#include "swf_abc/abc_audit.hpp"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <string>
#include <vector>

using namespace swf_abc;
using namespace swf_abc::wire;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                            \
    do {                                                                            \
        ++g_checks;                                                                \
        if (!(condition)) {                                                        \
            ++g_failures;                                                          \
            std::cerr << "  [FAIL] " << __FILE__ << ':' << __LINE__                \
                      << " CHECK(" #condition ")\n";                               \
        }                                                                           \
    } while (0)

void section(const std::string& title) {
    std::cout << "\n================================================================\n"
              << title << "\n================================================================\n";
}

std::string findingsSummary(const AuditReport& report) {
    std::string result;
    for (const Finding& finding : report.findings) {
        if (!result.empty()) result += "; ";
        result += finding.code + " @" + std::to_string(finding.abcOffset);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Minimal binary builder
// ---------------------------------------------------------------------------

struct ByteBuilder {
    std::vector<std::uint8_t> data;

    void u8(std::uint8_t value) { data.push_back(value); }

    void u16(std::uint16_t value) {
        data.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        data.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    }

    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            data.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void s24(std::int32_t value) {
        std::uint32_t raw = static_cast<std::uint32_t>(value);
        data.push_back(static_cast<std::uint8_t>(raw & 0xFFu));
        data.push_back(static_cast<std::uint8_t>((raw >> 8) & 0xFFu));
        data.push_back(static_cast<std::uint8_t>((raw >> 16) & 0xFFu));
    }

    // Canonical minimal LEB128 for a u30/u32 value.
    void leb(std::uint32_t value) {
        while (true) {
            std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7Fu);
            value >>= 7;
            if (value != 0) byte = static_cast<std::uint8_t>(byte | 0x80u);
            data.push_back(byte);
            if (value == 0) break;
        }
    }

    void rawBytes(std::initializer_list<std::uint8_t> bytes) {
        for (std::uint8_t byte : bytes) data.push_back(byte);
    }

    void bytes(const std::vector<std::uint8_t>& bytes) {
        data.insert(data.end(), bytes.begin(), bytes.end());
    }

    void text(const std::string& value) {
        data.insert(data.end(), value.begin(), value.end());
    }

    std::size_t size() const { return data.size(); }
};

// Build an ABC with one method (index 0) and one body containing `code`.
// The constant pool contains a single empty string at index 1 so the method
// name reference is valid.  All other pools/sections are empty.
std::vector<std::uint8_t> buildOneBodyAbc(
    const std::vector<std::uint8_t>& code,
    std::uint32_t maxStack = 4,
    std::uint32_t localCount = 4,
    std::uint32_t initScopeDepth = 0,
    std::uint32_t maxScopeDepth = 8,
    const std::vector<ExceptionModel>& exceptions = {}) {
    ByteBuilder abc;
    abc.u16(16); // minor ABC version
    abc.u16(46); // major ABC version

    // cpool_info
    abc.leb(0); // int_count
    abc.leb(0); // uint_count
    abc.leb(0); // double_count
    abc.leb(1); // string_count
    abc.leb(0); // string_info length: empty string at pool index 1
    abc.leb(0); // namespace_count
    abc.leb(0); // ns_set_count
    abc.leb(0); // multiname_count

    // method_info table
    abc.leb(1); // method_count
    abc.leb(0); // param_count
    abc.leb(0); // return_type (0 == void)
    abc.leb(1); // name -> string pool index 1 ("")
    abc.u8(0);  // flags

    // metadata_info table
    abc.leb(0);

    // instance_info / class_info tables
    abc.leb(0); // class_count

    // script_info table
    abc.leb(0);

    // method_body_info table
    abc.leb(1); // body_count
    abc.leb(0); // method index (0-based)
    abc.leb(maxStack);
    abc.leb(localCount);
    abc.leb(initScopeDepth);
    abc.leb(maxScopeDepth);
    abc.leb(static_cast<std::uint32_t>(code.size()));
    abc.bytes(code);

    abc.leb(static_cast<std::uint32_t>(exceptions.size()));
    for (const ExceptionModel& ex : exceptions) {
        abc.leb(ex.from);
        abc.leb(ex.to);
        abc.leb(ex.target);
        abc.leb(ex.excType);
        abc.leb(ex.varName);
    }
    abc.leb(0); // body trait_count

    return abc.data;
}

// Wrap raw ABC bytes in an FWS SWF with a degenerate RECT and one DoABC tag
// (tag type 82, 4 flag bytes + NUL-terminated name).  Uses the long tag
// header automatically when the body reaches 63 bytes.
std::vector<std::uint8_t> wrapInSwf(const std::vector<std::uint8_t>& abc,
                                    const std::string& name = "test") {
    ByteBuilder tag;
    tag.u32(0); // DoABC flags
    tag.text(name);
    tag.u8(0); // NUL terminator
    tag.bytes(abc);

    ByteBuilder swf;
    swf.u8('F');
    swf.u8('W');
    swf.u8('S');
    swf.u8(10); // SWF version
    const std::size_t lengthOffset = swf.size();
    swf.u32(0); // FileLength patched below
    swf.u8(0x00); // RECT: Nbits=0 -> 5 zero bits, byte-aligned

    const std::uint32_t tagLength = static_cast<std::uint32_t>(tag.size());
    if (tagLength < 0x3F) {
        swf.u16(static_cast<std::uint16_t>((kTagDoAbc << 6) | tagLength));
    } else {
        swf.u16(static_cast<std::uint16_t>((kTagDoAbc << 6) | 0x3F));
        swf.u32(tagLength);
    }
    swf.bytes(tag.data);
    swf.u16(0); // End tag

    const std::uint32_t totalLength = static_cast<std::uint32_t>(swf.size());
    swf.data[lengthOffset + 0] = static_cast<std::uint8_t>(totalLength & 0xFFu);
    swf.data[lengthOffset + 1] = static_cast<std::uint8_t>((totalLength >> 8) & 0xFFu);
    swf.data[lengthOffset + 2] = static_cast<std::uint8_t>((totalLength >> 16) & 0xFFu);
    swf.data[lengthOffset + 3] = static_cast<std::uint8_t>((totalLength >> 24) & 0xFFu);
    return swf.data;
}

// Build an SWF containing a single arbitrary raw tag (used by container tests).
std::vector<std::uint8_t> wrapRawTag(std::uint16_t tagType,
                                     const std::vector<std::uint8_t>& body) {
    ByteBuilder swf;
    swf.u8('F'); swf.u8('W'); swf.u8('S'); swf.u8(10);
    const std::size_t lengthOffset = swf.size();
    swf.u32(0);
    swf.u8(0x00); // RECT
    const std::uint32_t tagLength = static_cast<std::uint32_t>(body.size());
    if (tagLength < 0x3F) {
        swf.u16(static_cast<std::uint16_t>((tagType << 6) | tagLength));
    } else {
        swf.u16(static_cast<std::uint16_t>((tagType << 6) | 0x3F));
        swf.u32(tagLength);
    }
    swf.bytes(body);
    swf.u16(0);
    const std::uint32_t totalLength = static_cast<std::uint32_t>(swf.size());
    swf.data[lengthOffset] = static_cast<std::uint8_t>(totalLength & 0xFFu);
    swf.data[lengthOffset + 1] = static_cast<std::uint8_t>((totalLength >> 8) & 0xFFu);
    swf.data[lengthOffset + 2] = static_cast<std::uint8_t>((totalLength >> 16) & 0xFFu);
    swf.data[lengthOffset + 3] = static_cast<std::uint8_t>((totalLength >> 24) & 0xFFu);
    return swf.data;
}

std::vector<std::uint8_t> codeBytes(std::initializer_list<std::uint8_t> bytes) {
    return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
}

// ---------------------------------------------------------------------------
// Test scenarios
// ---------------------------------------------------------------------------

void testLegalAbcMethodBody() {
    section("[REQUIRED 1/5] Legal ABC method body (合法 ABC 方法体)");
    // getlocal 0; pushbyte 1; add; setlocal 0; returnvoid
    std::vector<std::uint8_t> code = codeBytes({
        op::GETLOCAL, 0x00,
        op::PUSHBYTE, 0x01,
        op::ADD,
        op::SETLOCAL, 0x00,
        op::RETURNVOID});
    std::vector<std::uint8_t> abc = buildOneBodyAbc(code, 4, 4);
    std::vector<std::uint8_t> swf = wrapInSwf(abc);

    AuditReport swfReport = auditSwf(swf);
    std::cout << "  swf findings: " << findingsSummary(swfReport) << '\n';
    CHECK(swfReport.clean);
    CHECK(swfReport.findings.empty());
    CHECK(swfReport.blocks.size() == 1);
    if (swfReport.blocks.size() == 1) {
        const AbcBlockResult& block = swfReport.blocks[0];
        CHECK(block.name == "test");
        CHECK(block.document.structurallyComplete);
        CHECK(block.document.bodies.size() == 1);
        if (block.document.bodies.size() == 1) {
            const BodyModel& body = block.document.bodies[0];
            CHECK(body.instructions.size() == 5);
            CHECK(body.maxStack == 4);
            CHECK(body.localCount == 4);
            std::string mnemonics;
            for (const InstructionModel& ins : body.instructions) {
                mnemonics += ins.mnemonic;
                mnemonics += ' ';
            }
            std::cout << "  decoded: " << mnemonics << '\n';
            CHECK(mnemonics.find("getlocal") != std::string::npos);
            CHECK(mnemonics.find("add") != std::string::npos);
            CHECK(mnemonics.find("setlocal") != std::string::npos);
            CHECK(mnemonics.find("returnvoid") != std::string::npos);
        }
    }

    AuditReport abcReport = auditAbc(abc);
    CHECK(abcReport.clean);

    // Same legal body streamed directly through the CLI-style file API path is
    // exercised by the CLI fixture test; here verify vector overloads.
    AuditReport vectorReport = auditSwf(std::vector<std::uint8_t>(swf));
    CHECK(vectorReport.clean);
}

void testLegalControlFlowAndExceptions() {
    section("Legal CFG: forward branch, loop merge and exception table");
    // Layout (offsets):
    //  0: pushnull
    //  1: iftrue +10 -> 11
    //  5: pushbyte 1
    //  7: jump +6 -> 13
    // 11: pushbyte 2
    // 13: pop
    // 14: returnvoid
    std::vector<std::uint8_t> code = {
        op::PUSHNULL,
        op::IFTRUE, 0x0A, 0x00, 0x00,
        op::PUSHBYTE, 0x01,
        op::JUMP, 0x06, 0x00, 0x00,
        op::PUSHBYTE, 0x02,
        op::POP,
        op::RETURNVOID};
    CHECK(code.size() == 15);

    ExceptionModel handler;
    handler.from = 0;
    handler.to = 15;   // to == code_len is allowed
    handler.target = 13; // valid instruction boundary (pop)
    handler.excType = 0;
    handler.varName = 0;

    std::vector<std::uint8_t> abc =
        buildOneBodyAbc(code, 4, 1, 0, 8, {handler});
    AuditReport report = auditSwf(wrapInSwf(abc, "cfg"));
    std::cout << "  findings: " << findingsSummary(report) << '\n';
    CHECK(report.clean);

    // Balanced scope usage must pass the scope-depth checks.
    std::vector<std::uint8_t> scopeCode = {
        op::PUSHNULL, op::PUSHSCOPE, op::POPSCOPE, op::RETURNVOID};
    std::vector<std::uint8_t> scopeAbc =
        buildOneBodyAbc(scopeCode, 2, 1, 0, 4);
    AuditReport scopeReport = auditAbc(scopeAbc);
    std::cout << "  scope findings: " << findingsSummary(scopeReport) << '\n';
    CHECK(scopeReport.clean);
}

void testMalformedSixByteU30() {
    section("[REQUIRED 2/5] Malformed 6-byte u30 LEB128 (畸形 6 字节 u30)");
    ByteBuilder abc;
    abc.u16(16);
    abc.u16(46);
    // int_count encoded as six LEB128 bytes (five continuation bytes plus a
    // terminal group) -> decoder must reject after five bytes.
    abc.rawBytes({0x80, 0x80, 0x80, 0x80, 0x80, 0x00});

    AuditReport swfReport = auditSwf(wrapInSwf(abc.data, "badleb"));
    std::cout << "  findings: " << findingsSummary(swfReport) << '\n';
    CHECK(swfReport.has(Issue::Leb128TooManyBytes));
    CHECK(!swfReport.clean);

    AuditReport abcReport = auditAbc(abc.data);
    CHECK(abcReport.has(Issue::Leb128TooManyBytes));

    // Non-canonical 5-byte encoding of zero with a redundant terminal group.
    ByteBuilder nonCanonical;
    nonCanonical.u16(16);
    nonCanonical.u16(46);
    nonCanonical.rawBytes({0x81, 0x80, 0x80, 0x80, 0x00});
    AuditReport ncReport = auditAbc(nonCanonical.data);
    std::cout << "  non-canonical findings: " << findingsSummary(ncReport) << '\n';
    CHECK(ncReport.has(Issue::Leb128NonCanonical));

    // u30 value exceeding 30 bits via a 5-byte group with high payload bits.
    ByteBuilder overflow;
    overflow.u16(16);
    overflow.u16(46);
    overflow.rawBytes({0xFF, 0xFF, 0xFF, 0xFF, 0x10}); // 0x10 at group 4 -> bit 32
    AuditReport ovReport = auditAbc(overflow.data);
    CHECK(ovReport.has(Issue::Leb128Overflow) ||
          ovReport.has(Issue::Leb128TooManyBytes));
}

void testMultinameOutOfRange() {
    section("[REQUIRED 3/5] Multiname out-of-range (Multiname 越界)");
    ByteBuilder abc;
    abc.u16(16);
    abc.u16(46);
    abc.leb(0); // int_count
    abc.leb(0); // uint_count
    abc.leb(0); // double_count
    abc.leb(1); // string_count
    abc.leb(1); // string length 1
    abc.u8('x'); // string[1] = "x"
    abc.leb(0); // namespace_count
    abc.leb(0); // ns_set_count
    abc.leb(1); // multiname_count
    abc.u8(kMnQName); // QName
    abc.leb(0);       // ns = 0 (reserved)
    abc.leb(99);      // name string index 99 > string_count 1
    abc.leb(0); // method_count
    abc.leb(0); // metadata_count
    abc.leb(0); // class_count
    abc.leb(0); // script_count
    abc.leb(0); // body_count

    AuditReport report = auditSwf(wrapInSwf(abc.data, "mn"));
    std::cout << "  findings: " << findingsSummary(report) << '\n';
    CHECK(report.has(Issue::MultinameRefOutOfRange));
    const Finding* finding = report.find(Issue::MultinameRefOutOfRange);
    CHECK(finding != nullptr);
    if (finding != nullptr) {
        CHECK(finding->detail.find("99") != std::string::npos);
    }

    // Structural reference: method return_type points past multiname_count.
    std::vector<std::uint8_t> code = {op::RETURNVOID};
    std::vector<std::uint8_t> legal = buildOneBodyAbc(code);
    // Rebuild a variant with one valid QName and a bad return type is covered
    // by the parser through a hand-built ABC below.
    ByteBuilder badReturn;
    badReturn.u16(16); badReturn.u16(46);
    badReturn.leb(0); badReturn.leb(0); badReturn.leb(0);
    badReturn.leb(1); badReturn.leb(0); // one empty string
    badReturn.leb(0); // namespaces
    badReturn.leb(0); // ns sets
    badReturn.leb(1); // one multiname: QName(0, string 1)
    badReturn.u8(kMnQName); badReturn.leb(0); badReturn.leb(1);
    badReturn.leb(1); // methods
    badReturn.leb(0);  // param count
    badReturn.leb(7);  // return_type = 7 > multiname_count 1
    badReturn.leb(1); // name string
    badReturn.u8(0);  // flags
    badReturn.leb(0); // metadata
    badReturn.leb(0); // classes
    badReturn.leb(0); // scripts
    badReturn.leb(0); // bodies
    AuditReport brReport = auditAbc(badReturn.data);
    std::cout << "  bad return type findings: " << findingsSummary(brReport) << '\n';
    CHECK(brReport.has(Issue::MultinameRefOutOfRange));
    (void)legal;
}

void testBranchIntoInstructionMiddle() {
    section("[REQUIRED 4/5] Branch target into instruction middle (跳转落入指令中部)");
    // jump at 0 with s24=5 -> target offset 5, which is the operand byte of
    // `pushbyte 0x01` at offset 4 (instruction at 4..5).  Real boundaries:
    // {0 (jump), 4 (pushbyte), 6 (returnvoid)}.
    std::vector<std::uint8_t> code = {
        op::JUMP, 0x05, 0x00, 0x00,
        op::PUSHBYTE, 0x01,
        op::RETURNVOID};
    CHECK(code.size() == 7);
    std::vector<std::uint8_t> abc = buildOneBodyAbc(code, 4, 4);
    AuditReport report = auditSwf(wrapInSwf(abc, "mid"));
    std::cout << "  findings: " << findingsSummary(report) << '\n';
    CHECK(report.has(Issue::BranchTargetNotInstructionStart));
    CHECK(!report.has(Issue::StackUnderflow));

    // Negative / out-of-code target must be reported as out of code.
    std::vector<std::uint8_t> badTarget = {
        op::JUMP, 0x01, 0x00, 0x80, // s24 = -0x7FFF? bytes 01 00 80 -> 0x800001 sign-extended
        op::RETURNVOID};
    std::vector<std::uint8_t> abc2 = buildOneBodyAbc(badTarget);
    AuditReport report2 = auditAbc(abc2);
    std::cout << "  out-of-code findings: " << findingsSummary(report2) << '\n';
    CHECK(report2.has(Issue::BranchTargetOutOfCode) ||
          report2.has(Issue::BranchTargetNotInstructionStart));
}

void testOperandStackUnderflow() {
    section("[REQUIRED 5/5] Operand stack underflow (操作数栈下溢)");
    // `pop` on an empty operand stack at method entry.
    std::vector<std::uint8_t> code = {op::POP, op::RETURNVOID};
    std::vector<std::uint8_t> abc = buildOneBodyAbc(code, 2, 1);
    AuditReport report = auditSwf(wrapInSwf(abc, "underflow"));
    std::cout << "  pop-underflow findings: " << findingsSummary(report) << '\n';
    CHECK(report.has(Issue::StackUnderflow));

    // `add` with only one pushed value.
    std::vector<std::uint8_t> codeAdd = {
        op::PUSHBYTE, 0x01,
        op::ADD,
        op::RETURNVOID};
    std::vector<std::uint8_t> abcAdd = buildOneBodyAbc(codeAdd, 4, 1);
    AuditReport addReport = auditAbc(abcAdd);
    std::cout << "  add-underflow findings: " << findingsSummary(addReport) << '\n';
    CHECK(addReport.has(Issue::StackUnderflow));

    // max_stack violation: declare max_stack=1 but push two values before add.
    std::vector<std::uint8_t> overflowCode = {
        op::PUSHBYTE, 0x01,
        op::PUSHBYTE, 0x02,
        op::ADD,
        op::RETURNVOID};
    std::vector<std::uint8_t> abcOverflow = buildOneBodyAbc(overflowCode, 1, 1);
    AuditReport overflowReport = auditAbc(abcOverflow);
    std::cout << "  max_stack findings: " << findingsSummary(overflowReport) << '\n';
    CHECK(overflowReport.has(Issue::StackOverflowMaxStack));
}

std::vector<std::uint8_t> buildInheritanceAbc(bool selfCycle) {
    ByteBuilder abc;
    abc.u16(16); abc.u16(46);
    abc.leb(0); // ints
    abc.leb(0); // uints
    abc.leb(0); // doubles
    // strings: [1]="A", [2]="ns", [3]="B"
    abc.leb(3);
    abc.leb(1); abc.u8('A');       // string[1] = "A"
    abc.leb(2); abc.text("ns");     // string[2] = "ns"
    abc.leb(1); abc.u8('B');       // string[3] = "B"
    abc.leb(1); // namespaces
    abc.u8(kNsNamespace);
    abc.leb(2); // namespace name -> string[2] ("ns")
    abc.leb(0); // ns sets
    abc.leb(2); // multinames
    // mn[1] = QName(ns=1, name=1 "A") -- the class itself
    abc.u8(kMnQName); abc.leb(1); abc.leb(1);
    // mn[2] = super class QName.  Self-cycle reuses the same resolved key
    // ("ns|A"); the acyclic control points at "B" (an external class).
    abc.u8(kMnQName);
    abc.leb(1);
    abc.leb(selfCycle ? 1 : 3);
    abc.leb(1); // methods
    abc.leb(0); // param count
    abc.leb(0); // return type
    abc.leb(1); // method name -> string[1]
    abc.u8(0);  // flags
    abc.leb(0); // metadata
    abc.leb(1); // class_count
    // instance_info[0]
    abc.leb(1); // name -> mn[1] ("A")
    abc.leb(2); // super_name -> mn[2]
    abc.u8(0);  // flags
    abc.leb(0); // interface count
    abc.leb(0); // iinit method index 0
    abc.leb(0); // trait count
    // class_info[0]
    abc.leb(0); // cinit method index 0
    abc.leb(0); // trait count
    abc.leb(0); // scripts
    abc.leb(0); // bodies
    return abc.data;
}

void testSuperChainCycle() {
    section("Inheritance super_name self-loop detection (继承链成环)");

    AuditReport cyclic =
        auditSwf(wrapInSwf(buildInheritanceAbc(true), "cycle"));
    std::cout << "  cycle findings: " << findingsSummary(cyclic) << '\n';
    CHECK(cyclic.has(Issue::SuperChainCycle));

    AuditReport acyclic =
        auditSwf(wrapInSwf(buildInheritanceAbc(false), "acyclic"));
    std::cout << "  acyclic findings: " << findingsSummary(acyclic) << '\n';
    CHECK(!acyclic.has(Issue::SuperChainCycle));
    CHECK(acyclic.clean);
}

void testLocalAndPoolIndexChecks() {
    section("Local slot and instruction pool index enforcement");

    // getlocal slot 5 with local_count=1 -> LocalSlotOutOfRange.
    std::vector<std::uint8_t> localCode = {
        op::GETLOCAL, 0x05, op::RETURNVOID};
    std::vector<std::uint8_t> localAbc = buildOneBodyAbc(localCode, 4, 1);
    AuditReport localReport = auditAbc(localAbc);
    std::cout << "  local findings: " << findingsSummary(localReport) << '\n';
    CHECK(localReport.has(Issue::LocalSlotOutOfRange));

    // getlocal3 fast form with local_count=2 -> out of range.
    std::vector<std::uint8_t> fastCode = {op::GETLOCAL3, op::RETURNVOID};
    std::vector<std::uint8_t> fastAbc = buildOneBodyAbc(fastCode, 4, 2);
    AuditReport fastReport = auditAbc(fastAbc);
    CHECK(fastReport.has(Issue::LocalSlotOutOfRange));

    // coerce with an invalid multiname index (preceded by pushnull to keep the
    // abstract stack balanced).
    std::vector<std::uint8_t> coerceCode = {
        op::PUSHNULL, op::COERCE, 0x09, op::RETURNVOID};
    std::vector<std::uint8_t> coerceAbc = buildOneBodyAbc(coerceCode);
    AuditReport coerceReport = auditAbc(coerceAbc);
    std::cout << "  coerce findings: " << findingsSummary(coerceReport) << '\n';
    CHECK(coerceReport.has(Issue::InstructionPoolIndexOutOfRange));

    // callproperty with an invalid multiname index.
    std::vector<std::uint8_t> callCode = {
        op::PUSHNULL, op::CALLPROPERTY, 0x09, 0x00, op::RETURNVOID};
    std::vector<std::uint8_t> callAbc = buildOneBodyAbc(callCode);
    AuditReport callReport = auditAbc(callAbc);
    std::cout << "  callproperty findings: " << findingsSummary(callReport) << '\n';
    CHECK(callReport.has(Issue::InstructionPoolIndexOutOfRange));

    // pushstring with index beyond the string pool.
    std::vector<std::uint8_t> pushCode = {
        op::PUSHSTRING, 0x05, op::POP, op::RETURNVOID};
    std::vector<std::uint8_t> pushAbc = buildOneBodyAbc(pushCode);
    AuditReport pushReport = auditAbc(pushAbc);
    CHECK(pushReport.has(Issue::InstructionPoolIndexOutOfRange));
}

void testExceptionTableChecks() {
    section("Exception table range and target boundary validation");
    // code: getlocal0 (62 00 @0..1), returnvoid (47 @2)  => code_len 3.
    std::vector<std::uint8_t> code = {op::GETLOCAL, 0x00, op::RETURNVOID};
    CHECK(code.size() == 3);

    ExceptionModel badTarget;
    badTarget.from = 0;
    badTarget.to = 3;
    badTarget.target = 1; // operand byte of getlocal -> not a boundary
    std::vector<std::uint8_t> abc1 = buildOneBodyAbc(code, 4, 4, 0, 8, {badTarget});
    AuditReport r1 = auditAbc(abc1);
    std::cout << "  bad target findings: " << findingsSummary(r1) << '\n';
    CHECK(r1.has(Issue::ExceptionTargetNotBoundary));

    ExceptionModel badRange;
    badRange.from = 5;
    badRange.to = 2; // from >= to
    badRange.target = 2;
    std::vector<std::uint8_t> abc2 = buildOneBodyAbc(code, 4, 4, 0, 8, {badRange});
    AuditReport r2 = auditAbc(abc2);
    std::cout << "  bad range findings: " << findingsSummary(r2) << '\n';
    CHECK(r2.has(Issue::ExceptionRangeInvalid));
}

void testSwfContainerLayer() {
    section("SWF header / RECT / tag / DoABC container checks");

    // Too short.
    AuditReport shortReport = auditSwf(std::vector<std::uint8_t>{'F', 'W', 'S', 10});
    CHECK(shortReport.has(Issue::SwfTooShort));

    // Bad signature.
    std::vector<std::uint8_t> badSig(32, 0);
    badSig[0] = 'X'; badSig[1] = 'Y'; badSig[2] = 'Z';
    AuditReport sigReport = auditSwf(badSig);
    CHECK(sigReport.has(Issue::SwfBadSignature));

    // Compressed signature diagnostics.
    std::vector<std::uint8_t> cws(32, 0);
    cws[0] = 'C'; cws[1] = 'W'; cws[2] = 'S';
    AuditReport cwsReport = auditSwf(cws);
    CHECK(cwsReport.has(Issue::SwfCompressed));

    // RECT with Nbits=31 needs (5 + 4*31)/8 = 16 bytes, but the stream has
    // only one RECT byte after the 8-byte header.
    std::vector<std::uint8_t> badRect = {
        'F', 'W', 'S', 10, 0x09, 0x00, 0x00, 0x00, // declared length 9
        0xFF}; // Nbits = top 5 bits = 31
    AuditReport rectReport = auditSwf(badRect);
    std::cout << "  rect findings: " << findingsSummary(rectReport) << '\n';
    CHECK(rectReport.has(Issue::RectTruncated));

    // Tag body truncation: tag 1 (ShowFrame) header claims 100 bytes.
    ByteBuilder truncatedTag;
    truncatedTag.u16(static_cast<std::uint16_t>((1 << 6) | 100)); // type 1, len 100
    truncatedTag.u8(0xAA); // only one body byte
    std::vector<std::uint8_t> truncSwf;
    {
        ByteBuilder swf;
        swf.u8('F'); swf.u8('W'); swf.u8('S'); swf.u8(10);
        const std::size_t lengthOffset = swf.size();
        swf.u32(0); // patched below
        swf.u8(0x00);
        swf.bytes(truncatedTag.data);
        swf.u16(0);
        const std::uint32_t total = static_cast<std::uint32_t>(swf.size());
        swf.data[lengthOffset] = static_cast<std::uint8_t>(total & 0xFFu);
        swf.data[lengthOffset + 1] = static_cast<std::uint8_t>((total >> 8) & 0xFFu);
        swf.data[lengthOffset + 2] = static_cast<std::uint8_t>((total >> 16) & 0xFFu);
        swf.data[lengthOffset + 3] = static_cast<std::uint8_t>((total >> 24) & 0xFFu);
        truncSwf = swf.data;
    }
    AuditReport tagReport = auditSwf(truncSwf);
    std::cout << "  tag findings: " << findingsSummary(tagReport) << '\n';
    CHECK(tagReport.has(Issue::TagBodyTruncated));

    // DoABC name without NUL terminator.
    ByteBuilder doabcBody;
    doabcBody.u32(0);
    doabcBody.text("no-nul-name"); // no terminator and no ABC
    AuditReport nameReport = auditSwf(wrapRawTag(kTagDoAbc, doabcBody.data));
    std::cout << "  doabc name findings: " << findingsSummary(nameReport) << '\n';
    CHECK(nameReport.has(Issue::DoabcNameUnterminated));

    // DoABC shorter than its 4 flag bytes.
    AuditReport flagsReport =
        auditSwf(wrapRawTag(kTagDoAbc, {0x01, 0x02}));
    CHECK(flagsReport.has(Issue::DoabcFlagsTruncated));

    // Long tag header path with a large legal DoABC body stays clean.
    std::vector<std::uint8_t> code;
    for (int i = 0; i < 40; ++i) code.push_back(op::NOP);
    code.push_back(op::RETURNVOID);
    std::vector<std::uint8_t> bigAbc = buildOneBodyAbc(code, 4, 1);
    CHECK(wrapInSwf(bigAbc).size() > 64); // forces long tag header
    AuditReport longReport = auditSwf(wrapInSwf(bigAbc, "long"));
    std::cout << "  long-tag findings: " << findingsSummary(longReport) << '\n';
    CHECK(longReport.clean);
}

void testLookupswitch() {
    section("lookupswitch special encoding and case target boundaries");
    // Layout (offsets):
    //   0: pushbyte 0                 (24 00)           -> switch index
    //   2: lookupswitch               (1B)
    //   3: default s24 = 13 -> target 15 (returnvoid)
    //   6: caseCount = 2
    //   7: case0 s24 = 14 -> target 16 (pushbyte 2)
    //  10: case1 s24 = 11 -> target 13 (pushbyte 1)
    //  13: pushbyte 1 (24 01)
    //  15: returnvoid (47)
    //  16: pushbyte 2 (24 02)
    //  18: returnvoid (47)
    std::vector<std::uint8_t> code = {
        op::PUSHBYTE, 0x00,
        op::LOOKUPSWITCH,
        0x0d, 0x00, 0x00, // default relative to switch offset 2 -> 15
        0x02,             // case count
        0x0e, 0x00, 0x00, // case0 -> 2 + 14 = 16
        0x0b, 0x00, 0x00, // case1 -> 2 + 11 = 13
        op::PUSHBYTE, 0x01,
        op::RETURNVOID,
        op::PUSHBYTE, 0x02,
        op::RETURNVOID};
    CHECK(code.size() == 19);
    std::vector<std::uint8_t> abc = buildOneBodyAbc(code, 4, 1);
    AuditReport report = auditAbc(abc);
    std::cout << "  valid switch findings: " << findingsSummary(report) << '\n';
    CHECK(report.clean);
    if (report.blocks.size() == 1 && report.blocks[0].document.bodies.size() == 1) {
        bool foundSwitch = false;
        for (const InstructionModel& ins : report.blocks[0].document.bodies[0].instructions) {
            if (ins.opcode == op::LOOKUPSWITCH) {
                foundSwitch = true;
                CHECK(ins.targets.size() == 3);
            }
        }
        CHECK(foundSwitch);
    }

    // Malformed: case0 offset points at offset 14, the operand byte of the
    // pushbyte at 13..14 -> not an instruction boundary.
    std::vector<std::uint8_t> badCode = {
        op::PUSHBYTE, 0x00,
        op::LOOKUPSWITCH,
        0x0d, 0x00, 0x00, // default -> 15 (valid)
        0x02,
        0x0c, 0x00, 0x00, // case0 -> 2 + 12 = 14 (mid pushbyte operand)
        0x0b, 0x00, 0x00, // case1 -> 13 (valid)
        op::PUSHBYTE, 0x01,
        op::RETURNVOID,
        op::PUSHBYTE, 0x02,
        op::RETURNVOID};
    AuditReport badReport = auditAbc(buildOneBodyAbc(badCode, 4, 1));
    std::cout << "  bad switch findings: " << findingsSummary(badReport) << '\n';
    CHECK(badReport.has(Issue::BranchTargetNotInstructionStart));
}

void testOptionsDisableSimulation() {
    section("AuditOptions: bytecode verification can be disabled");
    std::vector<std::uint8_t> code = {op::POP, op::RETURNVOID};
    std::vector<std::uint8_t> abc = buildOneBodyAbc(code, 2, 1);
    AuditOptions options;
    options.verifyBytecode = false;
    AuditReport report = auditAbc(abc, options);
    CHECK(!report.has(Issue::StackUnderflow));
    // Structural parsing still succeeds.
    CHECK(report.blocks.size() == 1);
    if (report.blocks.size() == 1) CHECK(report.blocks[0].document.bodies.size() == 1);
}

} // namespace

int main() {
    std::cout << "swf_abc_audit unit tests\n";

    testLegalAbcMethodBody();
    testLegalControlFlowAndExceptions();
    testMalformedSixByteU30();
    testMultinameOutOfRange();
    testBranchIntoInstructionMiddle();
    testOperandStackUnderflow();
    testLookupswitch();
    testSuperChainCycle();
    testLocalAndPoolIndexChecks();
    testExceptionTableChecks();
    testSwfContainerLayer();
    testOptionsDisableSimulation();

    std::cout << "\n================================================================\n";
    std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cout << "TESTS FAILED\n";
    return 1;
}
