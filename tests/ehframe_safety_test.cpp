#include "ehframe_safety/ehframe_safety.h"
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace {

using ehframe_safety::AnalyzeEhFrame;
using ehframe_safety::Architecture;
using ehframe_safety::ErrorCode;
using ehframe_safety::Options;
using ehframe_safety::Report;

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

// Minimal byte builder for synthetic .eh_frame sections.
class EhBuilder {
 public:
  void u8(uint8_t value) { bytes_.push_back(value); }

  void u16(uint16_t value) {
    u8(static_cast<uint8_t>(value & 0xff));
    u8(static_cast<uint8_t>((value >> 8) & 0xff));
  }

  void u32(uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      u8(static_cast<uint8_t>((value >> (8 * i)) & 0xff));
    }
  }

  void u64(uint64_t value) {
    for (int i = 0; i < 8; ++i) {
      u8(static_cast<uint8_t>((value >> (8 * i)) & 0xff));
    }
  }

  void raw(const std::vector<uint8_t>& data) {
    for (uint8_t byte : data) {
      u8(byte);
    }
  }

  void cstr(const std::string& value) {
    for (char ch : value) {
      u8(static_cast<uint8_t>(ch));
    }
    u8(0);
  }

  void uleb(uint64_t value) {
    do {
      uint8_t byte = static_cast<uint8_t>(value & 0x7f);
      value >>= 7;
      if (value != 0) {
        byte |= 0x80;
      }
      u8(byte);
    } while (value != 0);
  }

  void sleb(int64_t value) {
    bool done = false;
    while (!done) {
      uint8_t byte = static_cast<uint8_t>(value & 0x7f);
      value >>= 7;
      bool sign_bit = (byte & 0x40) != 0;
      if ((value == 0 && !sign_bit) || (value == -1 && sign_bit)) {
        done = true;
      } else {
        byte |= 0x80;
      }
      u8(byte);
    }
  }

  void record32(const std::function<void(EhBuilder&)>& body) {
    EhBuilder inner;
    body(inner);
    u32(static_cast<uint32_t>(inner.bytes_.size()));
    raw(inner.bytes_);
  }

  // Variant where the callback also receives the record's absolute section
  // offset (the position of its length prefix).
  void record32_at(const std::function<void(EhBuilder&, uint64_t)>& body) {
    uint64_t record_start = bytes_.size();
    EhBuilder inner;
    body(inner, record_start);
    u32(static_cast<uint32_t>(inner.bytes_.size()));
    raw(inner.bytes_);
  }

  void record64(const std::function<void(EhBuilder&)>& body) {
    EhBuilder inner;
    body(inner);
    u32(0xffffffffu);
    u64(inner.bytes_.size());
    raw(inner.bytes_);
  }

  void terminator() { u32(0); }

  const std::vector<uint8_t>& bytes() const { return bytes_; }
  std::size_t size() const { return bytes_.size(); }

 private:
  std::vector<uint8_t> bytes_;
};

constexpr uint8_t kPePcrel = 0x10;
constexpr uint8_t kPeUdata4 = 0x03;
constexpr uint8_t kPeAbsptr = 0x00;

Options BaseOptions() {
  Options options;
  options.architecture = Architecture::kX86_64;
  options.executable_ranges = {{0x400000, 0x500000}};
  return options;
}

// Build a CIE with "zPLR" augmentation (pcrel udata4 encodings).
void BuildZplrCie(EhBuilder& section) {
  section.record32([](EhBuilder& r) {
    r.u32(0);  // CIE_id
    r.u8(3);   // version
    r.cstr("zPLR");
    r.uleb(1);   // code_alignment_factor
    r.sleb(-8);  // data_alignment_factor
    r.uleb(16);  // return_address_register
    // Augmentation data follows the "zPLR" flag order: P then L then R.
    // length(7) = P(1+4) + L(1, omit) + R(1). L=omit so FDEs have no LSDA.
    r.uleb(7);
    r.u8(kPePcrel | kPeUdata4);   // P: personality encoding
    r.u32(0x1234);                // personality relative operand
    r.u8(0xff);                   // L: DW_EH_PE_omit
    r.u8(kPePcrel | kPeUdata4);   // R: FDE encoding
    // initial instructions
    r.u8(0x0c);  // DW_CFA_def_cfa
    r.uleb(7);
    r.uleb(8);
    r.u8(0x00);  // DW_CFA_nop
  });
}

}  // namespace

int main() {
  // ----------------------------------------------------------------------
  std::printf("[valid] x86-64 zPLR CIE + two FDEs (pcrel udata4)\n");
  {
    EhBuilder section;
    BuildZplrCie(section);

    auto emit_fde = [&](uint32_t pc_begin, uint32_t pc_range) {
      section.record32_at([&](EhBuilder& r, uint64_t record_start) {
        r.u32(static_cast<uint32_t>(record_start + 4));  // CIE_id -> CIE at 0
        r.u32(pc_begin - static_cast<uint32_t>(record_start + 8));
        r.u32(pc_range);
        r.uleb(0);  // FDE augmentation length
        r.u8(0x00); // DW_CFA_nop
      });
    };
    emit_fde(0x400100, 0x100);
    emit_fde(0x400300, 0x80);
    section.terminator();

    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(static_cast<bool>(report), "valid section should parse");
    Check(report.cies.size() == 1, "one CIE parsed");
    Check(report.fdes.size() == 2, "two FDEs parsed");
    if (report.cies.size() == 1) {
      const auto& cie = report.cies[0];
      Check(cie.version == 3, "CIE version 3");
      Check(cie.augmentation == "zPLR", "zPLR augmentation string");
      Check(cie.has_augmentation_z, "z flag detected");
      Check(cie.fde_encoding.raw == (kPePcrel | kPeUdata4),
            "R encoding decoded");
      Check(cie.lsda_encoding.is_omit, "L encoding decoded as omit");
      Check(cie.personality_encoding.raw == (kPePcrel | kPeUdata4),
            "P encoding decoded");
      Check(cie.data_alignment_factor == -8, "SLEB128 data alignment");
      Check(cie.return_address_register == 16, "RA register 16");
    }
    if (report.fdes.size() == 2) {
      Check(report.fdes[0].cie_offset == 0,
            "FDE0 back-reference hits CIE start 0");
      Check(report.fdes[0].pc_begin == 0x400100, "FDE0 pc_begin");
      Check(report.fdes[0].pc_range == 0x100, "FDE0 pc_range");
      Check(report.fdes[1].pc_begin == 0x400300, "FDE1 pc_begin");
      Check(report.fdes[1].cie_offset == 0,
            "FDE1 back-reference hits CIE start 0");
    }
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] forged CIE_pointer targeting non-CIE offset\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    section.record32_at([&](EhBuilder& r, uint64_t record_start) {
      // Back-reference resolves to offset 4 (inside the CIE body), not start.
      r.u32(static_cast<uint32_t>(record_start));  // target = field - id = 4
      r.u32(0x400100u - static_cast<uint32_t>(record_start + 8u));
      r.u32(0x100);
      r.uleb(0);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "forged pointer must be rejected");
    Check(report.error.code == ErrorCode::kInvalidCiePointer,
          "error code InvalidCiePointer");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] CIE_id larger than pointer field position\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    section.record32([&](EhBuilder& r) {
      r.u32(0xffffff00u);  // back-reference underflows
      r.u32(0x10);
      r.u32(0x100);
      r.uleb(0);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "underflowing CIE_id must be rejected");
    Check(report.error.code == ErrorCode::kInvalidCieOffset,
          "error code InvalidCieOffset");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] overlapping FDE code ranges\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    auto emit_fde = [&](uint32_t pc_begin, uint32_t pc_range) {
      section.record32_at([&](EhBuilder& r, uint64_t record_start) {
        r.u32(static_cast<uint32_t>(record_start + 4));
        r.u32(pc_begin - static_cast<uint32_t>(record_start + 8));
        r.u32(pc_range);
        r.uleb(0);
      });
    };
    emit_fde(0x400100, 0x100);  // [0x400100, 0x400200)
    emit_fde(0x400180, 0x40);   // overlaps
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "overlapping ranges must be rejected");
    Check(report.error.code == ErrorCode::kOverlappingFdeRanges,
          "error code OverlappingFdeRanges");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] FDE range outside executable .text\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    section.record32_at([&](EhBuilder& r, uint64_t record_start) {
      r.u32(static_cast<uint32_t>(record_start + 4));
      r.u32(0x600100u - static_cast<uint32_t>(record_start + 8));
      r.u32(0x100);
      r.uleb(0);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "out-of-text range must be rejected");
    Check(report.error.code == ErrorCode::kPcOutsideText,
          "error code PcOutsideText");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] PC_begin + PC_range 64-bit wrap (DWARF64)\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("zR");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.uleb(1);
      r.u8(kPeAbsptr);  // R: absolute udata8
      r.u8(0x00);
    });
    section.record64([](EhBuilder& r) {
      r.u64(30);  // CIE_id: DWARF32 CIE(18) + DWARF64 prefix(12)
      r.u64(0xffffffffffffff00ull);
      r.u64(0x200ull);  // sum wraps
      r.uleb(0);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "wrapping range must be rejected");
    Check(report.error.code == ErrorCode::kPcRangeOverflow,
          "error code PcRangeOverflow");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] DWARF64 CIE/FDE round trip\n");
  {
    EhBuilder section;
    section.record64([](EhBuilder& r) {
      r.u64(0);
      r.u8(1);  // version 1: u8 return address register
      r.cstr("");
      r.uleb(1);
      r.sleb(-4);
      r.u8(16);
      r.u8(0x00);
    });
    section.record64([](EhBuilder& r) {
      r.u64(38);  // CIE_id: field at abs 38, CIE record starts at abs 0
      r.u64(0x400500);
      r.u64(0x50);
      r.u8(0x00);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(static_cast<bool>(report), "DWARF64 section should parse");
    Check(report.cies.size() == 1 && report.cies[0].dwarf64,
          "DWARF64 CIE parsed");
    Check(report.fdes.size() == 1 && report.fdes[0].dwarf64 &&
              report.fdes[0].pc_begin == 0x400500,
          "DWARF64 FDE decoded");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] invalid DW_EH_PE encoding in R\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("zR");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.uleb(2);
      r.u8(0x53);  // reserved aligned application + udata4
      r.u8(0x00);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "reserved encoding must be rejected");
    Check(report.error.code == ErrorCode::kInvalidPointerEncoding,
          "error code InvalidPointerEncoding");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] indirect DW_EH_PE rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("zR");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.uleb(2);
      r.u8(0x73);  // indirect | pcrel | udata4
      r.u8(0x00);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "indirect encoding must be rejected");
    Check(report.error.code == ErrorCode::kInvalidPointerEncoding,
          "indirect rejected as InvalidPointerEncoding");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] restore_state stack underflow\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x0b);  // DW_CFA_restore_state without remember
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "restore underflow must be rejected");
    Check(report.error.code == ErrorCode::kRestoreStateUnderflow,
          "error code RestoreStateUnderflow");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] remember/restore balance and primary opcodes\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x40 | 5);  // DW_CFA_offset r5
      r.uleb(2);
      r.u8(0x80 | 6);  // DW_CFA_restore r6
      r.u8(0xc0 | 10); // DW_CFA_advance_loc 10
      r.u8(0x0a);      // remember
      r.u8(0x0b);      // restore
      r.u8(0x00);      // nop
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(static_cast<bool>(report), "balanced stream should parse");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] out-of-range register number (x86-64)\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x07);  // DW_CFA_undefined
      r.uleb(17);  // only 0..16 legal
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "register 17 must be rejected on x86-64");
    Check(report.error.code == ErrorCode::kRegisterOutOfRange,
          "error code RegisterOutOfRange");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] AArch64 register range 0..95\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(30);
      r.u8(0x07);  // DW_CFA_undefined
      r.uleb(95);  // legal on AArch64
    });
    section.terminator();
    Options options = BaseOptions();
    options.architecture = Architecture::kAArch64;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(static_cast<bool>(report), "register 95 legal on AArch64");

    EhBuilder bad;
    bad.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(30);
      r.u8(0x07);
      r.uleb(96);  // out of range
    });
    bad.terminator();
    Report bad_report =
        AnalyzeEhFrame(bad.bytes().data(), bad.size(), options);
    Check(!bad_report, "register 96 rejected on AArch64");
    Check(bad_report.error.code == ErrorCode::kRegisterOutOfRange,
          "AArch64 RegisterOutOfRange");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] DW_CFA_expression blocked by default policy\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x10);  // DW_CFA_expression
      r.uleb(5);
      r.uleb(2);   // block length
      r.u8(0x91);  // DW_OP_call_frame_cfa
      r.u8(0x97);  // DW_OP_nop
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "expression must be blocked by default");
    Check(report.error.code == ErrorCode::kExpressionBlocked,
          "error code ExpressionBlocked");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] whitelisted branch-free expression accepted\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x10);  // DW_CFA_expression
      r.uleb(5);
      r.uleb(6);   // block length
      r.u8(0x30);  // DW_OP_lit0
      r.u8(0x31);  // DW_OP_lit1
      r.u8(0x22);  // DW_OP_plus
      r.u8(0x93);  // DW_OP_piece
      r.uleb(4);
      r.u8(0x97);  // DW_OP_nop
    });
    section.terminator();
    Options options = BaseOptions();
    options.allow_whitelisted_expressions = true;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(static_cast<bool>(report), "whitelisted expression should parse");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] backward DW_OP_skip rejected in whitelist mode\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x10);  // DW_CFA_expression
      r.uleb(5);
      r.uleb(3);
      r.u8(0x2f);  // DW_OP_skip
      r.u16(0xfffe);  // -2: backward jump
    });
    section.terminator();
    Options options = BaseOptions();
    options.allow_whitelisted_expressions = true;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(!report, "backward jump must be rejected");
    Check(report.error.code == ErrorCode::kExpressionJump,
          "error code ExpressionJump");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] non-whitelisted DW_OP (deref) rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x10);
      r.uleb(5);
      r.uleb(1);
      r.u8(0x06);  // DW_OP_deref (memory load, not whitelisted)
    });
    section.terminator();
    Options options = BaseOptions();
    options.allow_whitelisted_expressions = true;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(!report, "DW_OP_deref must be rejected");
    Check(report.error.code == ErrorCode::kExpressionNotWhitelisted,
          "error code ExpressionNotWhitelisted");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] expression stack overflow rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x10);
      r.uleb(5);
      r.uleb(5);
      r.u8(0x30);
      r.u8(0x30);
      r.u8(0x30);
      r.u8(0x30);
      r.u8(0x30);  // 5 literals with limit set to 3
    });
    section.terminator();
    Options options = BaseOptions();
    options.allow_whitelisted_expressions = true;
    options.max_expression_stack = 3;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(!report, "expression stack overflow must be rejected");
    Check(report.error.code == ErrorCode::kExpressionStackOverflow,
          "error code ExpressionStackOverflow");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] truncated record length exceeds section\n");
  {
    EhBuilder section;
    section.u32(100);  // claims 100 body bytes
    section.u32(0);
    section.u8(3);
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "truncated record must be rejected");
    Check(report.error.code == ErrorCode::kTruncatedRecord,
          "error code TruncatedRecord");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] reserved DWARF64 zero length rejected\n");
  {
    EhBuilder section;
    section.u32(0xffffffffu);
    section.u64(0);  // reserved 64-bit length
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "zero DWARF64 length must be rejected");
    Check(report.error.code == ErrorCode::kUnsupportedLength,
          "error code UnsupportedLength");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] trailing bytes after zero terminator\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    section.terminator();
    section.u8(0x41);
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "trailing data must be rejected");
    Check(report.error.code == ErrorCode::kTrailingData,
          "error code TrailingData");

    Options permissive = BaseOptions();
    permissive.reject_trailing_data = false;
    Report ok_report = AnalyzeEhFrame(section.bytes().data(), section.size(),
                                      permissive);
    Check(static_cast<bool>(ok_report),
          "trailing data tolerated when policy disables the check");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] unknown augmentation flag rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("zX");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.uleb(0);  // augmentation length
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "unknown flag must be rejected");
    Check(report.error.code == ErrorCode::kUnknownAugmentation,
          "error code UnknownAugmentation");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] illegal CIE version rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(4);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "version 4 must be rejected");
    Check(report.error.code == ErrorCode::kUnknownVersion,
          "error code UnknownVersion");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] LEB128 longer than 64 bits rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      for (int i = 0; i < 10; ++i) {
        r.u8(0x80);  // ten continuation bytes
      }
      r.u8(0x01);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "overlong LEB128 must be rejected");
    Check(report.error.code == ErrorCode::kLeb128TooLong,
          "error code Leb128TooLong");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] unconsumed bytes inside record rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.u8(0x00);
      r.u8(0x00);
      r.u8(0x17);  // reserved extended opcode -> unknown instruction
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "junk inside record must be rejected");
    Check(report.error.code == ErrorCode::kInvalidInstruction,
          "junk byte surfaces as InvalidInstruction");
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] remember_state stack overflow rejected\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      for (int i = 0; i < 5; ++i) {
        r.u8(0x0a);  // remember x5, never restored
      }
    });
    section.terminator();
    Options options = BaseOptions();
    options.max_remember_depth = 3;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(!report, "remember overflow must be rejected");
    Check(report.error.code == ErrorCode::kStateStackOverflow,
          "error code StateStackOverflow");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] empty section (immediate terminator)\n");
  {
    EhBuilder section;
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(static_cast<bool>(report), "empty section should parse");
    Check(report.cies.empty() && report.fdes.empty(), "no records");
  }

  // ----------------------------------------------------------------------
  std::printf("[robust] null buffer and zero-size section are safe\n");
  {
    Report null_report = AnalyzeEhFrame(nullptr, 0, BaseOptions());
    Check(static_cast<bool>(null_report), "null with zero size is accepted");
    Report bad_report = AnalyzeEhFrame(nullptr, 8, BaseOptions());
    Check(!bad_report, "null with non-zero size is rejected");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] adjacent and zero-length FDE ranges coexist\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    auto emit = [&](uint32_t pc_begin, uint32_t pc_range) {
      section.record32_at([&](EhBuilder& r, uint64_t record_start) {
        r.u32(static_cast<uint32_t>(record_start + 4));
        r.u32(pc_begin - static_cast<uint32_t>(record_start + 8));
        r.u32(pc_range);
        r.uleb(0);
        r.u8(0x00);
      });
    };
    emit(0x400100, 0x100);  // [0x400100, 0x400200)
    emit(0x400200, 0x80);   // adjacent, no overlap
    emit(0x400280, 0x00);   // zero-length marker
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(static_cast<bool>(report), "adjacent/zero-length ranges accepted");
    Check(report.fdes.size() == 3, "three FDEs parsed");
  }

  // ----------------------------------------------------------------------
  std::printf("[valid] textrel encoding and DW_CFA_set_loc instruction\n");
  {
    EhBuilder section;
    section.record32([](EhBuilder& r) {
      r.u32(0);
      r.u8(3);
      r.cstr("zR");
      r.uleb(1);
      r.sleb(-8);
      r.uleb(16);
      r.uleb(1);
      r.u8(0x23);  // R: textrel | udata4
      r.u8(0x00);
      // DW_CFA_set_loc (abs udata4) then advance_loc1
      r.u8(0x01);
      r.u32(0x400100);
      r.u8(0x02);
      r.u8(10);
    });
    section.record32_at([](EhBuilder& r, uint64_t record_start) {
      r.u32(static_cast<uint32_t>(record_start + 4));
      r.u32(0x100);  // textrel: text_base 0x400000 + 0x100 = 0x400100
      r.u32(0x40);   // range (absolute udata4)
      r.uleb(0);
      r.u8(0x00);
    });
    section.terminator();
    Options options = BaseOptions();
    options.text_base = 0x400000;
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), options);
    Check(static_cast<bool>(report), "textrel/set_loc section should parse");
    if (report.fdes.size() == 1) {
      Check(report.fdes[0].pc_begin == 0x400100, "textrel pc_begin");
    }
  }

  // ----------------------------------------------------------------------
  std::printf("[attack] FDE referencing another FDE (not a CIE) rejected\n");
  {
    EhBuilder section;
    BuildZplrCie(section);
    // First valid FDE; the second FDE points at the first FDE's start.
    section.record32_at([](EhBuilder& r, uint64_t record_start) {
      r.u32(static_cast<uint32_t>(record_start + 4));
      r.u32(0x400100u - static_cast<uint32_t>(record_start + 8));
      r.u32(0x40);
      r.uleb(0);
      r.u8(0x00);
    });
    uint64_t second_start = section.size();
    section.record32_at([&](EhBuilder& r, uint64_t record_start) {
      (void)record_start;
      // Back-reference targets the first FDE length prefix, not any CIE.
      r.u32(static_cast<uint32_t>(second_start));
      r.u32(0x400200u - static_cast<uint32_t>(record_start + 8));
      r.u32(0x40);
      r.uleb(0);
      r.u8(0x00);
    });
    section.terminator();
    Report report =
        AnalyzeEhFrame(section.bytes().data(), section.size(), BaseOptions());
    Check(!report, "FDE-to-FDE reference must be rejected");
    Check(report.error.code == ErrorCode::kInvalidCiePointer,
          "FDE-to-FDE yields InvalidCiePointer");
  }

  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
