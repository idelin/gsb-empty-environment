// Unit tests for ljbcscan. Every mandated attack class is exercised with
// hand-built LuaJIT bytecode vectors:
//   - ULEB128 overflow / overlong / non-canonical (incl. ULEB128_33)
//   - prototype stack underflow / residual unpaired / depth bomb
//   - register / upvalue / constant operand out of range
//   - JMP/FORL/ITERL biased jump out of bounds / invalid target
// Plus clean-vector, big-endian, JSON and file-API checks.

#include "ljbcscan/ljbc_scan.hpp"

#include "ljbc_builder.hpp"
#include "ljbc_proto_stack.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace ljbcscan;
using namespace ljbctest;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    ++g_checks;                                                                \
    if (!(cond)) {                                                             \
      ++g_failures;                                                           \
      std::cerr << "  CHECK FAILED at " << __FILE__ << ':' << __LINE__        \
                << " in " << __func__ << ": " << #cond << '\n';               \
    }                                                                          \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    ++g_checks;                                                                \
    auto _va = (a);                                                            \
    auto _vb = (b);                                                            \
    if (!(_va == _vb)) {                                                       \
      ++g_failures;                                                           \
      std::cerr << "  CHECK_EQ FAILED at " << __FILE__ << ':' << __LINE__     \
                << " in " << __func__ << ": " << #a << "=" << _va              \
                << " vs " << #b << "=" << _vb << '\n';                         \
    }                                                                          \
  } while (0)

ScanReport scan_bytes(const std::vector<uint8_t>& bytes,
                      const ScanOptions& options = {}) {
  return ljbcscan::scan(bytes.data(), bytes.size(), options);
}

ScanReport scan_proto(const std::vector<uint8_t>& proto_body,
                      uint8_t flags = 0x02, const ScanOptions& options = {}) {
  return scan_bytes(raw_chunk(2, flags, proto_body), options);
}

std::vector<uint32_t> finding_pcs(const ScanReport& report, Code code) {
  std::vector<uint32_t> pcs;
  for (const Finding& f : report.findings) {
    if (f.code == code && f.pc != UINT32_MAX) pcs.push_back(f.pc);
  }
  return pcs;
}

struct VecSink : detail::FindingSink {
  std::vector<Finding> findings;
  void add(Finding finding) override { findings.push_back(std::move(finding)); }
};

// Minimal valid root prototype used by several tests.
Proto minimal_proto(uint32_t framesize = 2) {
  Proto p;
  p.framesize = framesize;
  p.insns = {ad("FUNCF", framesize, 0), ad("RET0", 0, 1)};
  return p;
}

std::vector<uint8_t> minimal_chunk(bool big_endian = false,
                                   uint8_t flags = 0x02) {
  Chunk chunk;
  chunk.flags = flags;
  chunk.root = minimal_proto(2);
  return chunk.build(big_endian);
}

// ---------------------------------------------------------------------------
// Header / magic / version / flags
// ---------------------------------------------------------------------------

void test_header_basics() {
  std::cout << "[ RUN  ] header basics\n";

  ScanReport empty = scan(std::vector<uint8_t>{});
  CHECK(empty.has(Code::BadMagic));
  CHECK(empty.aborted);

  ScanReport garbage = scan_bytes({'h', 'e', 'l', 'l', 'o'});
  CHECK(garbage.has(Code::BadMagic));

  ScanReport magic_only = scan_bytes({0x1B, 'L', 'J'});
  CHECK(magic_only.has(Code::TruncatedHeader));

  ScanReport magic_version = scan_bytes({0x1B, 'L', 'J', 2});
  CHECK(magic_version.has(Code::TruncatedHeader));

  ScanReport bad_flags = scan_bytes({0x1B, 'L', 'J', 2, 0x10});
  CHECK(bad_flags.has(Code::BadFlags));
  CHECK(bad_flags.aborted);

  // Unknown version is a warning; the v2-compatible body still parses.
  Chunk chunk;
  chunk.version = 9;
  chunk.root = minimal_proto(2);
  ScanReport bad_version = scan_bytes(chunk.build());
  CHECK(bad_version.has(Code::BadVersion));
  CHECK(!bad_version.has_errors()); // warning only
  CHECK_EQ(bad_version.protos.size(), 1u);

  // A clean stripped v2 chunk parses without any alert.
  ScanReport clean = scan_bytes(minimal_chunk());
  CHECK(clean.parsed);
  CHECK(!clean.has_errors());
  CHECK_EQ(clean.findings.size(), 0u);
  CHECK_EQ(clean.header.version, 2u);
  CHECK(clean.header.stripped);
  CHECK(!clean.header.big_endian);
  CHECK_EQ(clean.protos.size(), 1u);
  if (clean.protos.size() == 1) CHECK_EQ(clean.protos[0].sizebc, 2u);

  // FFI + FR2 flags are decoded and accepted on a LE stripped body.
  Chunk fr2;
  fr2.flags = 0x0E; // STRIP | FFI | FR2
  fr2.root = minimal_proto(2);
  ScanReport fr2_report = scan_bytes(fr2.build());
  CHECK(fr2_report.header.ffi);
  CHECK(fr2_report.header.fr2);
  CHECK(fr2_report.header.stripped);
  CHECK(!fr2_report.header.big_endian);
  CHECK(!fr2_report.has_errors());
}

// ---------------------------------------------------------------------------
// ULEB128 / ULEB128_33 overflow and canonicality
// ---------------------------------------------------------------------------

void test_uleb_overflow_and_canonical() {
  std::cout << "[ RUN  ] uleb overflow / non-canonical\n";

  // Non-canonical two-byte encoding of zero: 0x80 0x00 as numparams.
  ScanReport noncanon = scan_proto({0x80, 0x00});
  CHECK(noncanon.has(Code::UlebNonCanonical));

  // 5-byte ULEB whose payload exceeds 32 bits (0x1FFFFFFFF) as framesize.
  ScanReport overflow =
      scan_proto({0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F});
  CHECK(overflow.has(Code::UlebOverflow));

  // Overlong continuation run (six bytes) -> shift would pass 32 bits.
  ScanReport too_long =
      scan_proto({0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00});
  CHECK(too_long.has(Code::UlebTooLong));

  // Truncated ULEB mid-count.
  ScanReport truncated = scan_proto({0x00, 0x80});
  CHECK(truncated.has(Code::TruncatedStream));

  // ULEB128_33 path: non-canonical knum low word (0x80 0x00).
  Proto p = minimal_proto(2);
  p.kn.push_back({0x80, 0x00});
  Chunk chunk;
  chunk.root = p;
  ScanReport kn_noncanon = scan_bytes(chunk.build());
  CHECK(kn_noncanon.has(Code::UlebNonCanonical));

  // Canonical ULEB128_33 encodings (int 0, int -1, double 1.5) parse clean.
  Proto nums = minimal_proto(2);
  nums.kn.push_back(knum_integer(0));
  nums.kn.push_back(knum_integer(1));
  nums.kn.push_back(knum_integer(-1));
  nums.kn.push_back(knum_number(1.5));
  Chunk nums_chunk;
  nums_chunk.root = nums;
  ScanReport nums_report = scan_bytes(nums_chunk.build());
  CHECK(!nums_report.has_errors());
  if (nums_report.protos.size() == 1)
    CHECK_EQ(nums_report.protos[0].sizekn, 4u);
}

void test_table_length_product_overflow() {
  std::cout << "[ RUN  ] table length product overflow\n";

  // sizebc = 0x40000001 -> sizebc * 4 = 0x100000004, which wraps a 32-bit
  // table byte size to 4 in a naive host. The hardened scanner must flag the
  // product overflow before touching the instruction array.
  Writer w;
  w.uleb(0);              // numparams
  w.uleb(2);              // framesize
  w.uleb(0);              // sizeuv
  w.uleb(0);              // sizekgc
  w.uleb(0);              // sizekn
  w.uleb(0x40000001u);    // sizebc (canonical 5-byte ULEB)
  ScanReport report = scan_proto(w.take());
  CHECK(report.has(Code::LengthProductOverflow));
  CHECK(report.aborted);
  const Finding* f = report.first(Code::LengthProductOverflow);
  CHECK(f != nullptr);
  if (f) {
    CHECK_EQ(f->actual, uint64_t(0x100000004ull));
    CHECK_EQ(f->limit, uint64_t(0xFFFFFFFFull));
  }

  // A declared instruction count whose byte length simply exceeds the buffer
  // is reported as truncation (no product wrap).
  Writer t;
  t.uleb(0);
  t.uleb(2);
  t.uleb(0);
  t.uleb(0);
  t.uleb(0);
  t.uleb(10); // needs 40 instruction bytes; none follow
  ScanReport trunc = scan_proto(t.take());
  CHECK(trunc.has(Code::TruncatedStream));
  CHECK(!trunc.has(Code::LengthProductOverflow));
}

// ---------------------------------------------------------------------------
// Prototype stack: underflow guard, residual, depth bomb, balanced nesting
// ---------------------------------------------------------------------------

void test_proto_stack_guard_underflow() {
  std::cout << "[ RUN  ] proto stack underflow guard (white box)\n";

  detail::ProtoStack stack;
  VecSink sink;
  stack.push(0, "root");
  stack.push(1, "root/kgc[0].child");
  CHECK(stack.pop(&sink, 100));
  CHECK_EQ(stack.size(), 1u);
  CHECK(stack.pop(&sink, 101));
  CHECK(stack.empty());

  // One extra pop on the empty stack is the underflow condition.
  CHECK(!stack.pop(&sink, 102));
  CHECK_EQ(stack.underflow_count(), 1u);
  CHECK_EQ(sink.findings.size(), 1u);
  CHECK(sink.findings[0].code == Code::ProtoStackUnderflow);
  CHECK_EQ(stack.push_count(), 2u);
  CHECK_EQ(stack.pop_count(), 2u);
  CHECK_EQ(stack.max_depth(), 1u);

  // Pop without a sink still counts the underflow without crashing.
  CHECK(!stack.pop(nullptr, 103));
  CHECK_EQ(stack.underflow_count(), 2u);
}

std::vector<uint8_t> make_leaf_body() {
  return minimal_proto(2).body();
}

void test_proto_stack_depth_bomb() {
  std::cout << "[ RUN  ] proto nesting depth bomb\n";

  std::vector<uint8_t> next = make_leaf_body();
  for (int i = 0; i < 8; ++i) {
    Proto wrapper;
    wrapper.framesize = 4;
    wrapper.insns = {ad("FUNCF", 4, 0), ad("RET0", 0, 1)};
    wrapper.kgc.push_back(kgc_child(next));
    next = wrapper.body();
  }
  std::vector<uint8_t> bomb = raw_chunk(2, 0x02, next);

  ScanOptions options;
  options.max_proto_depth = 4;
  ScanReport report = scan_bytes(bomb, options);
  CHECK(report.has(Code::ProtoDepthLimit));
  CHECK(report.aborted);
  const Finding* alert = report.first(Code::ProtoDepthLimit);
  CHECK(alert != nullptr);
  if (alert) {
    CHECK(alert->actual > alert->limit);
    CHECK_EQ(alert->limit, 4u);
  }
}

void test_proto_stack_residual() {
  std::cout << "[ RUN  ] residual unpaired prototype\n";

  Writer w;
  w.u8(0x1B);
  w.u8('L');
  w.u8('J');
  w.u8(2);
  w.u8(0x02); // stripped LE
  // Root prototype header.
  w.uleb(0); // numparams
  w.uleb(2); // framesize
  w.uleb(0); // sizeuv
  w.uleb(1); // sizekgc
  w.uleb(0); // sizekn
  w.uleb(2); // sizebc
  w.u32(ad("FUNCF", 2, 0), false);
  w.u32(ad("RET0", 0, 1), false);
  w.u8(0); // BCDUMP_KGC_CHILD tag
  w.u8(0); // Child body: only numparams=0, then EOF (truncated).

  ScanReport report = scan_bytes(w.take());
  CHECK(report.has(Code::TruncatedStream));
  CHECK(report.has(Code::ProtoStackResidual));
  const Finding* residual = report.first(Code::ProtoStackResidual);
  CHECK(residual != nullptr);
  if (residual) CHECK_EQ(residual->actual, 2u); // root + open child
}

void test_proto_stack_balanced_nesting() {
  std::cout << "[ RUN  ] balanced nested prototypes\n";

  std::vector<uint8_t> grand = minimal_proto(2).body();

  Proto child_b;
  child_b.framesize = 4;
  child_b.insns = {ad("FUNCF", 4, 0), ad("RET0", 0, 1)};
  child_b.kgc.push_back(kgc_child(grand));
  std::vector<uint8_t> body_b = child_b.body();

  std::vector<uint8_t> body_a = minimal_proto(3).body();

  Proto root;
  root.framesize = 6;
  root.insns = {ad("FUNCF", 6, 0), ad("RET0", 0, 1)};
  root.kgc.push_back(kgc_child(body_a));
  root.kgc.push_back(kgc_child(body_b));

  Chunk chunk;
  chunk.root = root;
  ScanReport report = scan_bytes(chunk.build());
  CHECK(!report.has_errors());
  CHECK_EQ(report.protos.size(), 4u); // root, A, B, grand
  CHECK_EQ(report.max_depth_reached, 2u);
  CHECK_EQ(report.proto_push_count, 4u);
  CHECK_EQ(report.proto_pop_count, 4u);
  CHECK(report.has(Code::ProtoStackUnderflow) == false);
}

// ---------------------------------------------------------------------------
// Operand bounds: registers / upvalues / constants
// ---------------------------------------------------------------------------

void test_operand_baseline_all_in_range() {
  std::cout << "[ RUN  ] operand baseline (all references in range)\n";

  Proto p;
  p.framesize = 6;
  p.sizeuv = 2;
  p.uv_table = {0x00, 0x01};
  p.kgc = {kgc_string("a"), kgc_string("bb")};
  p.kn = {knum_integer(1), knum_integer(2)};
  p.insns = {
      ad("FUNCF", 6, 0),              // pc0 frame size, not a register
      ad("KSTR", 0, 0),               // pc1 R0 = kgc[0]
      ad("KNUM", 1, 1),               // pc2 R1 = kn[1]
      ad("UGET", 2, 1),               // pc3 R2 = uv[1]
      ad("MOV", 3, 0),                // pc4 R3 = R0
      abc("ADDVV", 4, 0, 1),          // pc5 R4 = R0 + R1
      abc("ADDVN", 4, 0, 0),          // pc6 R4 = R0 + kn[0] (C index)
      abc("TGETS", 5, 0, 1),          // pc7 R5 = R0[kgc[1]] (C index)
      ad("USETV", 0, 3),              // pc8 uv[0] = R3
      ad("RET0", 0, 1),               // pc9
  };

  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());
  CHECK(report.parsed);
  if (report.has_errors()) {
    for (const Finding& f : report.findings) std::cerr << "    " << f.toString() << '\n';
  }
  CHECK(!report.has_errors());
  CHECK_EQ(report.findings.size(), 0u);
}

void test_register_out_of_range() {
  std::cout << "[ RUN  ] register operand out of range\n";

  Proto p;
  p.framesize = 3;
  p.insns = {
      ad("FUNCF", 3, 0),       // pc0
      ad("MOV", 5, 0),         // pc1 A=5 >= 3
      ad("MOV", 0, 9),         // pc2 D=9 >= 3
      abc("ADDVV", 0, 7, 1),   // pc3 B=7 >= 3
      abc("ADDVV", 0, 1, 8),   // pc4 C=8 >= 3
      ad("RET0", 0, 1),        // pc5
  };
  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());

  CHECK_EQ(report.count(Code::RegisterOutOfRange), 4u);
  std::vector<uint32_t> pcs = finding_pcs(report, Code::RegisterOutOfRange);
  CHECK_EQ(pcs.size(), 4u);
  CHECK((std::find(pcs.begin(), pcs.end(), 1u) != pcs.end()));
  CHECK((std::find(pcs.begin(), pcs.end(), 2u) != pcs.end()));
  CHECK((std::find(pcs.begin(), pcs.end(), 3u) != pcs.end()));
  CHECK((std::find(pcs.begin(), pcs.end(), 4u) != pcs.end()));

  const Finding* first = report.first(Code::RegisterOutOfRange);
  CHECK(first != nullptr);
  if (first) {
    CHECK_EQ(first->table, std::string("register"));
    CHECK_EQ(first->limit, 3u);
  }
}

void test_upvalue_out_of_range() {
  std::cout << "[ RUN  ] upvalue index out of range\n";

  Proto p;
  p.framesize = 2;
  p.sizeuv = 1;
  p.uv_table = {0x00};
  p.insns = {
      ad("FUNCF", 2, 0), // pc0
      ad("UGET", 0, 2),  // pc1 D=2 >= sizeuv=1
      ad("USETV", 3, 0), // pc2 A=3 >= sizeuv=1 (D=R0 valid)
      ad("RET0", 0, 1),  // pc3
  };
  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());

  CHECK_EQ(report.count(Code::UpvalueOutOfRange), 2u);
  std::vector<uint32_t> pcs = finding_pcs(report, Code::UpvalueOutOfRange);
  CHECK_EQ(pcs.size(), 2u);
  CHECK((std::find(pcs.begin(), pcs.end(), 1u) != pcs.end()));
  CHECK((std::find(pcs.begin(), pcs.end(), 2u) != pcs.end()));
}

void test_numeric_constant_out_of_range() {
  std::cout << "[ RUN  ] knum index out of range\n";

  Proto p;
  p.framesize = 2;
  p.kn = {knum_integer(1)}; // sizekn = 1
  p.insns = {
      ad("FUNCF", 2, 0),     // pc0
      ad("KNUM", 0, 5),      // pc1 D=5 >= 1
      abc("ADDVN", 0, 0, 4), // pc2 C=4 >= 1 (8-bit C index)
      ad("RET0", 0, 1),      // pc3
  };
  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());

  CHECK_EQ(report.count(Code::ConstIndexOutOfRange), 2u);
  for (const Finding& f : report.findings) {
    if (f.code == Code::ConstIndexOutOfRange) CHECK_EQ(f.table, std::string("knum"));
  }
}

void test_kgc_constant_out_of_range() {
  std::cout << "[ RUN  ] kgc index out of range\n";

  Proto p;
  p.framesize = 2;
  p.kgc = {kgc_string("x")}; // sizekgc = 1
  p.insns = {
      ad("FUNCF", 2, 0), // pc0
      ad("KSTR", 0, 3),  // pc1 D=3 >= 1
      abc("TGETS", 0, 0, 2), // pc2 C=2 >= 1
      ad("GGET", 0, 7),  // pc3 D=7 >= 1
      ad("FNEW", 0, 0),  // pc4 D=0 in range
      ad("RET0", 0, 1),  // pc5
  };
  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());

  CHECK_EQ(report.count(Code::ConstIndexOutOfRange), 3u);
  for (const Finding& f : report.findings) {
    if (f.code == Code::ConstIndexOutOfRange) CHECK_EQ(f.table, std::string("kgc"));
  }
  CHECK(!report.has(Code::BadOpcode));
}

void test_bad_opcode() {
  std::cout << "[ RUN  ] unknown opcode\n";

  Proto p;
  p.framesize = 2;
  p.insns = {
      ad("FUNCF", 2, 0),
      detail::pack_abc(200, 0, 0, 0), // opcode 200 beyond the 97-entry table
      ad("RET0", 0, 1),
  };
  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());
  CHECK(report.has(Code::BadOpcode));
  const Finding* f = report.first(Code::BadOpcode);
  CHECK(f != nullptr);
  if (f) CHECK_EQ(f->pc, 1u);
}

// ---------------------------------------------------------------------------
// Jump validation: JMP / FORL / ITERL biased targets
// ---------------------------------------------------------------------------

Proto valid_jump_proto() {
  Proto p;
  p.framesize = 4;
  p.insns = {
      ad("FUNCF", 4, 0),              // pc0
      ad("JMP", 0, jump_d(3)),        // pc1 -> pc5 (0+1+3)
      ad("KSHORT", 1, 1),            // pc2
      ad("RET1", 1, 2),               // pc3
      ad("JMP", 0, jump_d(-2)),       // pc4 -> pc3 (4+1-2)
      ad("RET0", 0, 1),               // pc5 target
  };
  return p;
}

void test_jump_valid_targets() {
  std::cout << "[ RUN  ] jump valid targets\n";

  Chunk chunk;
  chunk.root = valid_jump_proto();
  ScanReport report = scan_bytes(chunk.build());
  if (report.has_errors()) {
    for (const Finding& f : report.findings) std::cerr << "    " << f.toString() << '\n';
  }
  CHECK(!report.has(Code::JumpOutOfRange));
  CHECK(!report.has(Code::JumpTargetInvalid));
  CHECK(!report.has_errors());
}

void test_jump_out_of_range() {
  std::cout << "[ RUN  ] jump out of bounds (JMP/FORL/ITERL)\n";

  // JMP backward bias runs below index 0.
  Proto low;
  low.framesize = 2;
  low.insns = {ad("FUNCF", 2, 0), ad("JMP", 0, 0x0000), ad("RET0", 0, 1)};
  Chunk low_chunk;
  low_chunk.root = low;
  ScanReport r_low = scan_bytes(low_chunk.build());
  CHECK(r_low.has(Code::JumpOutOfRange));
  const Finding* f_low = r_low.first(Code::JumpOutOfRange);
  CHECK(f_low != nullptr);
  if (f_low) {
    CHECK_EQ(f_low->pc, 1u);
    CHECK_EQ(f_low->operand, std::string("D"));
  }

  // JMP forward bias runs past sizebc.
  Proto high;
  high.framesize = 2;
  high.insns = {ad("FUNCF", 2, 0), ad("JMP", 0, 0xFFFF), ad("RET0", 0, 1)};
  Chunk high_chunk;
  high_chunk.root = high;
  ScanReport r_high = scan_bytes(high_chunk.build());
  CHECK(r_high.has(Code::JumpOutOfRange));

  // FORL with a large negative bias.
  Proto forl;
  forl.framesize = 2;
  forl.insns = {
      ad("FUNCF", 2, 0),
      ad("MOV", 0, 0),
      ad("FORL", 1, 0x0001), // delta = 1 - 0x8000
      ad("RET0", 0, 1),
  };
  Chunk forl_chunk;
  forl_chunk.root = forl;
  ScanReport r_forl = scan_bytes(forl_chunk.build());
  CHECK(r_forl.has(Code::JumpOutOfRange));
  CHECK((finding_pcs(r_forl, Code::JumpOutOfRange) == std::vector<uint32_t>{2}));

  // ITERL with a large positive bias.
  Proto iterl;
  iterl.framesize = 2;
  iterl.insns = {
      ad("FUNCF", 2, 0),
      ad("MOV", 0, 0),
      ad("ITERL", 1, 0xFFFF),
      ad("RET0", 0, 1),
  };
  Chunk iterl_chunk;
  iterl_chunk.root = iterl;
  ScanReport r_iterl = scan_bytes(iterl_chunk.build());
  CHECK(r_iterl.has(Code::JumpOutOfRange));
  CHECK((finding_pcs(r_iterl, Code::JumpOutOfRange) == std::vector<uint32_t>{2}));
}

void test_jump_target_invalid_opcode() {
  std::cout << "[ RUN  ] jump into invalid instruction position\n";

  Proto p;
  p.framesize = 4;
  p.insns = {
      ad("FUNCF", 4, 0),
      ad("JMP", 0, jump_d(3)), // pc1 -> pc5
      ad("KSHORT", 1, 1),
      ad("MOV", 1, 0),
      ad("RET0", 0, 1),
      detail::pack_abc(200, 0, 0, 0), // pc5: unknown opcode at jump target
  };
  Chunk chunk;
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());
  CHECK(report.has(Code::JumpTargetInvalid));
  CHECK(report.has(Code::BadOpcode));
  const Finding* jump = report.first(Code::JumpTargetInvalid);
  CHECK(jump != nullptr);
  if (jump) CHECK_EQ(jump->pc, 1u);
  const Finding* bad = report.first(Code::BadOpcode);
  CHECK(bad != nullptr);
  if (bad) CHECK_EQ(bad->pc, 5u);
}

void test_big_endian_jumps_and_operands() {
  std::cout << "[ RUN  ] big-endian flag handling\n";

  Chunk be_clean;
  be_clean.flags = 0x03; // BE | STRIP
  be_clean.root = valid_jump_proto();
  ScanReport clean = scan_bytes(be_clean.build(true));
  CHECK(clean.header.big_endian);
  CHECK(!clean.has(Code::JumpOutOfRange));
  CHECK(!clean.has(Code::JumpTargetInvalid));
  CHECK(!clean.has_errors());

  Proto oob;
  oob.framesize = 2;
  oob.insns = {ad("FUNCF", 2, 0), ad("JMP", 0, 0x0000), ad("RET0", 0, 1)};
  Chunk be_bad;
  be_bad.flags = 0x03;
  be_bad.root = oob;
  ScanReport bad = scan_bytes(be_bad.build(true));
  CHECK(bad.has(Code::JumpOutOfRange));

  // BE register OOB is decoded after byte swapping.
  Proto reg;
  reg.framesize = 2;
  reg.insns = {ad("FUNCF", 2, 0), ad("MOV", 9, 0), ad("RET0", 0, 1)};
  Chunk be_reg;
  be_reg.flags = 0x03;
  be_reg.root = reg;
  ScanReport reg_report = scan_bytes(be_reg.build(true));
  CHECK(reg_report.has(Code::RegisterOutOfRange));
}

// ---------------------------------------------------------------------------
// Non-stripped debug tail round trip
// ---------------------------------------------------------------------------

void test_non_stripped_debug_roundtrip() {
  std::cout << "[ RUN  ] non-stripped debug tail\n";

  Proto p = minimal_proto(2);
  p.with_debug_tail = true;
  Chunk chunk;
  chunk.flags = 0x00; // no STRIP -> chunkname + debug tail
  chunk.chunkname = "=test.lua";
  chunk.root = p;
  ScanReport report = scan_bytes(chunk.build());
  if (report.has_errors()) {
    for (const Finding& f : report.findings) std::cerr << "    " << f.toString() << '\n';
  }
  CHECK(report.header.stripped == false);
  CHECK_EQ(report.header.chunkname, std::string("=test.lua"));
  CHECK(!report.has_errors());
  CHECK_EQ(report.protos.size(), 1u);
}

// ---------------------------------------------------------------------------
// Structured output and file API
// ---------------------------------------------------------------------------

void test_json_and_file_api() {
  std::cout << "[ RUN  ] JSON output and scan_file\n";

  Proto bad;
  bad.framesize = 3;
  bad.insns = {ad("FUNCF", 3, 0), ad("MOV", 5, 0), ad("RET0", 0, 1)};
  Chunk chunk;
  chunk.root = bad;
  std::vector<uint8_t> bytes = chunk.build();
  ScanReport report = scan_bytes(bytes);
  std::string json = report.toJson();
  CHECK(json.find("\"code\":\"REGISTER_OUT_OF_RANGE\"") != std::string::npos);
  CHECK(json.find("\"proto_path\":\"root\"") != std::string::npos);
  CHECK(json.find("\"severity\":\"ERROR\"") != std::string::npos);

  ScanReport clean = scan_bytes(minimal_chunk());
  std::string clean_json = clean.toJson();
  CHECK(clean_json.find("\"findings\":[]") != std::string::npos);
  CHECK(clean_json.find("\"version\":2") != std::string::npos);
  CHECK(clean.toText().find("1 prototype") != std::string::npos);

  const char* tmpdir = std::getenv("TMPDIR");
  std::string dir = tmpdir ? tmpdir : "/tmp";
  std::string path = dir + "/ljbcscan_test_sample.bin";
  {
    std::vector<uint8_t> sample = minimal_chunk();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    CHECK(out.good());
    out.write(reinterpret_cast<const char*>(sample.data()),
              static_cast<std::streamsize>(sample.size()));
  }
  FileScanResult file_result = scan_file(path);
  CHECK(file_result.ok);
  if (file_result.ok) {
    CHECK(file_result.report.parsed);
    CHECK(!file_result.report.has_errors());
  }
  std::remove(path.c_str());

  FileScanResult missing = scan_file(dir + "/ljbcscan_does_not_exist_xyz.bin");
  CHECK(!missing.ok);
  CHECK(!missing.io_error.empty());
}

} // namespace

int main() {
  test_header_basics();
  test_uleb_overflow_and_canonical();
  test_table_length_product_overflow();
  test_proto_stack_guard_underflow();
  test_proto_stack_depth_bomb();
  test_proto_stack_residual();
  test_proto_stack_balanced_nesting();
  test_operand_baseline_all_in_range();
  test_register_out_of_range();
  test_upvalue_out_of_range();
  test_numeric_constant_out_of_range();
  test_kgc_constant_out_of_range();
  test_bad_opcode();
  test_jump_valid_targets();
  test_jump_out_of_range();
  test_jump_target_invalid_opcode();
  test_big_endian_jumps_and_operands();
  test_non_stripped_debug_roundtrip();
  test_json_and_file_api();

  std::cout << "\n==== ljbc-tests: " << g_checks << " checks, " << g_failures
            << " failures ====\n";
  return g_failures == 0 ? 0 : 1;
}
