#include "ehframe_safety/ehframe_safety.h"
#include <map>

namespace ehframe_safety {
namespace {

// --- DW_EH_PE_* pointer encodings -------------------------------------------
constexpr uint8_t kPeAbsptr = 0x00;
constexpr uint8_t kPeUleb128 = 0x01;
constexpr uint8_t kPeUdata2 = 0x02;
constexpr uint8_t kPeUdata4 = 0x03;
constexpr uint8_t kPeUdata8 = 0x04;
constexpr uint8_t kPeSleb128 = 0x09;
constexpr uint8_t kPeSdata2 = 0x0a;
constexpr uint8_t kPeSdata4 = 0x0b;
constexpr uint8_t kPeSdata8 = 0x0c;
constexpr uint8_t kPePcrel = 0x10;
constexpr uint8_t kPeTextrel = 0x20;
constexpr uint8_t kPeDatarel = 0x30;
constexpr uint8_t kPeFuncrel = 0x40;
constexpr uint8_t kPeIndirect = 0x70;
constexpr uint8_t kPeOmit = 0xff;

// --- DW_CFA_* opcodes --------------------------------------------------------
constexpr uint8_t kCfaNop = 0x00;
constexpr uint8_t kCfaSetLoc = 0x01;
constexpr uint8_t kCfaAdvanceLoc1 = 0x02;
constexpr uint8_t kCfaAdvanceLoc2 = 0x03;
constexpr uint8_t kCfaAdvanceLoc4 = 0x04;
constexpr uint8_t kCfaOffsetExtended = 0x05;
constexpr uint8_t kCfaRestoreExtended = 0x06;
constexpr uint8_t kCfaUndefined = 0x07;
constexpr uint8_t kCfaSameValue = 0x08;
constexpr uint8_t kCfaRegister = 0x09;
constexpr uint8_t kCfaRememberState = 0x0a;
constexpr uint8_t kCfaRestoreState = 0x0b;
constexpr uint8_t kCfaDefCfa = 0x0c;
constexpr uint8_t kCfaDefCfaRegister = 0x0d;
constexpr uint8_t kCfaDefCfaOffset = 0x0e;
constexpr uint8_t kCfaDefCfaExpression = 0x0f;
constexpr uint8_t kCfaExpression = 0x10;
constexpr uint8_t kCfaValExpression = 0x11;
constexpr uint8_t kCfaOffsetExtendedSf = 0x12;
constexpr uint8_t kCfaDefCfaSf = 0x13;
constexpr uint8_t kCfaDefCfaOffsetSf = 0x14;
constexpr uint8_t kCfaValOffset = 0x15;
constexpr uint8_t kCfaValOffsetSf = 0x16;
constexpr uint8_t kCfaGnuWindowSave = 0x2d;
constexpr uint8_t kCfaGnuArgsSize = 0x2e;
constexpr uint8_t kCfaGnuNegativeOffsetExtended = 0x2f;

// --- whitelisted DW_OP_* opcodes --------------------------------------------
constexpr uint8_t kOpDup = 0x12;
constexpr uint8_t kOpDrop = 0x13;
constexpr uint8_t kOpOver = 0x14;
constexpr uint8_t kOpPick = 0x15;
constexpr uint8_t kOpSwap = 0x16;
constexpr uint8_t kOpRot = 0x17;
constexpr uint8_t kOpAbs = 0x19;
constexpr uint8_t kOpAnd = 0x1a;
constexpr uint8_t kOpDiv = 0x1b;
constexpr uint8_t kOpMinus = 0x1c;
constexpr uint8_t kOpMod = 0x1d;
constexpr uint8_t kOpMul = 0x1e;
constexpr uint8_t kOpNeg = 0x1f;
constexpr uint8_t kOpNot = 0x20;
constexpr uint8_t kOpOr = 0x21;
constexpr uint8_t kOpPlus = 0x22;
constexpr uint8_t kOpPlusUconst = 0x23;
constexpr uint8_t kOpShl = 0x24;
constexpr uint8_t kOpShr = 0x25;
constexpr uint8_t kOpShra = 0x26;
constexpr uint8_t kOpXor = 0x27;
constexpr uint8_t kOpBra = 0x28;
constexpr uint8_t kOpEq = 0x29;
constexpr uint8_t kOpGe = 0x2a;
constexpr uint8_t kOpGt = 0x2b;
constexpr uint8_t kOpLe = 0x2c;
constexpr uint8_t kOpLt = 0x2d;
constexpr uint8_t kOpNe = 0x2e;
constexpr uint8_t kOpSkip = 0x2f;
constexpr uint8_t kOpLit0 = 0x30;
constexpr uint8_t kOpLit31 = 0x4f;
constexpr uint8_t kOpReg0 = 0x50;
constexpr uint8_t kOpReg31 = 0x6f;
constexpr uint8_t kOpBreg0 = 0x70;
constexpr uint8_t kOpBreg31 = 0x8f;
constexpr uint8_t kOpRegx = 0x90;
constexpr uint8_t kOpFrameBase = 0x91;
constexpr uint8_t kOpBregx = 0x92;
constexpr uint8_t kOpPiece = 0x93;
constexpr uint8_t kOpNop = 0x97;
constexpr uint8_t kOpCallFrameCfa = 0x9d;
constexpr uint8_t kOpBitPiece = 0x9e;

struct ParseError {
  ErrorCode code;
  uint64_t offset;
  std::string message;
};

class Reader {
 public:
  Reader(const uint8_t* data, std::size_t size, uint64_t base_offset)
      : data_(data), size_(size), pos_(0), base_(base_offset) {}

  uint64_t abs_offset() const { return base_ + pos_; }
  std::size_t local_pos() const { return pos_; }
  std::size_t remaining() const { return size_ - pos_; }
  bool eof() const { return pos_ == size_; }

  void require(std::size_t count) const {
    if (count > remaining()) {
      throw ParseError{ErrorCode::kTruncatedRecord, base_ + pos_,
                       "unexpected end of record"};
    }
  }

  Reader bounded_slice(std::size_t length) {
    require(length);
    Reader child(data_ + pos_, length, base_ + pos_);
    pos_ += length;
    return child;
  }

  uint8_t read_u8() {
    require(1);
    return data_[pos_++];
  }

  uint16_t read_u16() {
    require(2);
    uint32_t low = data_[pos_];
    uint32_t high = data_[pos_ + 1];
    pos_ += 2;
    return static_cast<uint16_t>(low | (high << 8));
  }

  uint32_t read_u32() {
    require(4);
    uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      value |= static_cast<uint32_t>(data_[pos_ + i]) << (8 * i);
    }
    pos_ += 4;
    return value;
  }

  uint64_t read_u64() {
    require(8);
    uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
      value |= static_cast<uint64_t>(data_[pos_ + i]) << (8 * i);
    }
    pos_ += 8;
    return value;
  }

  uint64_t read_uleb128() {
    uint64_t result = 0;
    unsigned shift = 0;
    while (true) {
      uint8_t byte = read_u8();
      if (shift >= 64) {
        throw ParseError{ErrorCode::kLeb128TooLong, abs_offset(),
                         "ULEB128 exceeds 64 bits"};
      }
      result |= static_cast<uint64_t>(byte & 0x7f) << shift;
      if ((byte & 0x80) == 0) {
        return result;
      }
      shift += 7;
    }
  }

  int64_t read_sleb128() {
    uint64_t result = 0;
    unsigned shift = 0;
    uint8_t byte = 0;
    while (true) {
      byte = read_u8();
      if (shift >= 64) {
        throw ParseError{ErrorCode::kLeb128TooLong, abs_offset(),
                         "SLEB128 exceeds 64 bits"};
      }
      result |= static_cast<uint64_t>(byte & 0x7f) << shift;
      shift += 7;
      if ((byte & 0x80) == 0) {
        break;
      }
    }
    if (shift < 64 && (byte & 0x40) != 0) {
      result |= (~uint64_t{0}) << shift;
    }
    return static_cast<int64_t>(result);
  }

  std::string read_cstring() {
    std::string result;
    while (true) {
      uint8_t ch = read_u8();
      if (ch == 0) {
        return result;
      }
      result.push_back(static_cast<char>(ch));
    }
  }

 private:
  const uint8_t* data_;
  std::size_t size_;
  std::size_t pos_;
  uint64_t base_;
};

struct DecodeContext {
  uint64_t text_base = 0;
  uint64_t data_base = 0;
};

void validate_encoding(uint8_t encoding, bool permit_omit, uint64_t offset) {
  if (encoding == kPeOmit) {
    if (!permit_omit) {
      throw ParseError{ErrorCode::kInvalidPointerEncoding, offset,
                       "DW_EH_PE_omit is not legal here"};
    }
    return;
  }
  uint8_t format = encoding & 0x0f;
  switch (format) {
    case kPeAbsptr:
    case kPeUleb128:
    case kPeUdata2:
    case kPeUdata4:
    case kPeUdata8:
    case kPeSleb128:
    case kPeSdata2:
    case kPeSdata4:
    case kPeSdata8:
      break;
    default:
      throw ParseError{ErrorCode::kInvalidPointerEncoding, offset,
                       "reserved/illegal DW_EH_PE data format"};
  }
  uint8_t application = encoding & 0xf0;
  switch (application) {
    case kPeAbsptr:
    case kPePcrel:
    case kPeTextrel:
    case kPeDatarel:
    case kPeFuncrel:
      break;
    case kPeIndirect:
      throw ParseError{ErrorCode::kInvalidPointerEncoding, offset,
                       "DW_EH_PE_indirect cannot be resolved statically"};
    default:
      throw ParseError{ErrorCode::kInvalidPointerEncoding, offset,
                       "reserved/illegal DW_EH_PE application modifier"};
  }
}

uint64_t decode_encoded(Reader& reader, uint8_t encoding,
                        const DecodeContext& context) {
  uint64_t offset = reader.abs_offset();
  validate_encoding(encoding, /*permit_omit=*/false, offset);
  uint8_t application = encoding & 0xf0;
  uint8_t format = encoding & 0x0f;

  uint64_t base = 0;
  switch (application) {
    case kPeAbsptr:
    case kPeFuncrel:
      base = 0;
      break;
    case kPePcrel:
      base = offset;
      break;
    case kPeTextrel:
      base = context.text_base;
      break;
    case kPeDatarel:
      base = context.data_base;
      break;
    default:
      throw ParseError{ErrorCode::kInvalidPointerEncoding, offset,
                       "unsupported pointer encoding application"};
  }

  uint64_t value = 0;
  switch (format) {
    case kPeAbsptr:
    case kPeUdata8:
      value = reader.read_u64();
      break;
    case kPeUleb128:
      value = reader.read_uleb128();
      break;
    case kPeUdata2:
      value = reader.read_u16();
      break;
    case kPeUdata4:
      value = reader.read_u32();
      break;
    case kPeSleb128:
      value = static_cast<uint64_t>(reader.read_sleb128());
      break;
    case kPeSdata2:
      value = static_cast<uint64_t>(
          static_cast<int64_t>(static_cast<int16_t>(reader.read_u16())));
      break;
    case kPeSdata4:
      value = static_cast<uint64_t>(
          static_cast<int64_t>(static_cast<int32_t>(reader.read_u32())));
      break;
    case kPeSdata8:
      value = static_cast<uint64_t>(
          static_cast<int64_t>(reader.read_u64()));
      break;
    default:
      throw ParseError{ErrorCode::kInvalidPointerEncoding, offset,
                       "unsupported pointer encoding format"};
  }

  uint64_t result = 0;
  if (__builtin_add_overflow(base, value, &result)) {
    throw ParseError{ErrorCode::kPcRangeOverflow, offset,
                     "encoded pointer addition overflows 64 bits"};
  }
  return result;
}

uint32_t RegisterCount(Architecture architecture) {
  switch (architecture) {
    case Architecture::kX86_64:
      return 17;  // 0..16
    case Architecture::kAArch64:
      return 96;  // 0..95
  }
  return 0;
}

void CheckRegister(uint64_t reg, uint32_t register_count, uint64_t offset) {
  if (reg >= register_count) {
    throw ParseError{ErrorCode::kRegisterOutOfRange, offset,
                     "register number exceeds architecture limit"};
  }
}

// Statically validate a single DWARF expression block. The default policy
// rejects every expression; with the whitelist policy only branch-free,
// memory-free DW_OP sequences are accepted and jump targets/stack depth are
// bounded.
void ValidateExpression(Reader block, const Options& options,
                        uint32_t register_count) {
  if (!options.allow_whitelisted_expressions) {
    throw ParseError{ErrorCode::kExpressionBlocked, block.abs_offset(),
                     "DW_CFA_*expression is forbidden by policy"};
  }
  uint32_t depth = 0;
  const uint32_t max_depth = options.max_expression_stack;
  while (!block.eof()) {
    uint64_t op_offset = block.abs_offset();
    uint8_t op = block.read_u8();
    auto push = [&]() {
      if (depth >= max_depth) {
        throw ParseError{ErrorCode::kExpressionStackOverflow, op_offset,
                         "DWARF expression stack exceeds depth limit"};
      }
      ++depth;
    };
    auto pop = [&]() {
      if (depth == 0) {
        throw ParseError{ErrorCode::kExpressionTruncated, op_offset,
                         "DWARF expression stack underflow"};
      }
      --depth;
    };

    if (op == kOpSkip || op == kOpBra) {
      int16_t delta = static_cast<int16_t>(block.read_u16());
      if (delta < 0) {
        throw ParseError{ErrorCode::kExpressionJump, op_offset,
                         "backward DWARF expression branch is forbidden"};
      }
      if (op == kOpBra) {
        pop();
      }
      continue;
    }
    if (op == kOpNop) {
      continue;
    }
    if (op >= kOpLit0 && op <= kOpLit31) {
      push();
      continue;
    }
    if (op >= kOpReg0 && op <= kOpReg31) {
      CheckRegister(op - kOpReg0, register_count, op_offset);
      push();
      continue;
    }
    if (op >= kOpBreg0 && op <= kOpBreg31) {
      CheckRegister(op - kOpBreg0, register_count, op_offset);
      block.read_sleb128();
      push();
      continue;
    }
    switch (op) {
      case kOpRegx: {
        uint64_t reg = block.read_uleb128();
        CheckRegister(reg, register_count, op_offset);
        push();
        break;
      }
      case kOpBregx: {
        uint64_t reg = block.read_uleb128();
        CheckRegister(reg, register_count, op_offset);
        block.read_sleb128();
        push();
        break;
      }
      case kOpFrameBase:
      case kOpCallFrameCfa:
        push();
        break;
      case kOpDup:
        if (depth == 0) {
          throw ParseError{ErrorCode::kExpressionTruncated, op_offset,
                           "DW_OP_dup on empty expression stack"};
        }
        push();
        break;
      case kOpDrop:
        pop();
        break;
      case kOpOver:
        if (depth < 2) {
          throw ParseError{ErrorCode::kExpressionTruncated, op_offset,
                           "DW_OP_over needs two stack entries"};
        }
        push();
        break;
      case kOpPick: {
        uint64_t index = block.read_uleb128();
        if (index >= depth) {
          throw ParseError{ErrorCode::kExpressionTruncated, op_offset,
                           "DW_OP_pick index out of range"};
        }
        push();
        break;
      }
      case kOpSwap:
      case kOpRot:
        if (depth < (op == kOpSwap ? 2u : 3u)) {
          throw ParseError{ErrorCode::kExpressionTruncated, op_offset,
                           "expression stack manipulation underflow"};
        }
        break;
      case kOpAbs:
      case kOpNeg:
      case kOpNot:
      case kOpPlusUconst:
        pop();
        if (op == kOpPlusUconst) {
          block.read_uleb128();
        }
        push();
        break;
      case kOpAnd:
      case kOpDiv:
      case kOpMinus:
      case kOpMod:
      case kOpMul:
      case kOpOr:
      case kOpPlus:
      case kOpShl:
      case kOpShr:
      case kOpShra:
      case kOpXor:
      case kOpEq:
      case kOpGe:
      case kOpGt:
      case kOpLe:
      case kOpLt:
      case kOpNe:
        pop();
        pop();
        push();
        break;
      case kOpPiece:
        block.read_uleb128();
        depth = 0;
        break;
      case kOpBitPiece:
        block.read_uleb128();
        block.read_uleb128();
        depth = 0;
        break;
      default:
        throw ParseError{ErrorCode::kExpressionNotWhitelisted, op_offset,
                         "DWARF expression opcode is not whitelisted"};
    }
  }
}

struct InstructionPolicy {
  const Options* options;
  uint32_t register_count;
  PointerEncoding fde_encoding;
  DecodeContext decode_context;
};

void ValidateInstructions(Reader body, const InstructionPolicy& policy) {
  uint32_t remember_depth = 0;
  while (!body.eof()) {
    uint64_t insn_offset = body.abs_offset();
    uint8_t opcode = body.read_u8();
    uint8_t primary = opcode & 0xc0;
    if (primary == 0x40 || primary == 0x80) {
      CheckRegister(opcode & 0x3f, policy.register_count, insn_offset);
      if (primary == 0x40) {
        body.read_uleb128();  // DW_CFA_offset factored offset
      }
      continue;
    }
    if (primary == 0xc0) {
      continue;  // DW_CFA_advance_loc (delta in low 6 bits)
    }

    switch (opcode) {
      case kCfaNop:
        break;
      case kCfaSetLoc: {
        uint8_t abs_encoding =
            static_cast<uint8_t>(kPeAbsptr | policy.fde_encoding.format);
        decode_encoded(body, abs_encoding, policy.decode_context);
        break;
      }
      case kCfaAdvanceLoc1:
        body.read_u8();
        break;
      case kCfaAdvanceLoc2:
        body.read_u16();
        break;
      case kCfaAdvanceLoc4:
        body.read_u32();
        break;
      case kCfaOffsetExtended: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        body.read_uleb128();
        break;
      }
      case kCfaOffsetExtendedSf: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        body.read_sleb128();
        break;
      }
      case kCfaRestoreExtended:
      case kCfaUndefined:
      case kCfaSameValue:
      case kCfaDefCfaRegister: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        break;
      }
      case kCfaRegister: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        uint64_t target = body.read_uleb128();
        CheckRegister(target, policy.register_count, insn_offset);
        break;
      }
      case kCfaRememberState:
        if (remember_depth >= policy.options->max_remember_depth) {
          throw ParseError{ErrorCode::kStateStackOverflow, insn_offset,
                           "DW_CFA_remember_state depth limit exceeded"};
        }
        ++remember_depth;
        break;
      case kCfaRestoreState:
        if (remember_depth == 0) {
          throw ParseError{ErrorCode::kRestoreStateUnderflow, insn_offset,
                           "DW_CFA_restore_state without remember_state"};
        }
        --remember_depth;
        break;
      case kCfaDefCfa: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        body.read_uleb128();
        break;
      }
      case kCfaDefCfaSf: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        body.read_sleb128();
        break;
      }
      case kCfaDefCfaOffset:
        body.read_uleb128();
        break;
      case kCfaDefCfaOffsetSf:
      case kCfaValOffsetSf:
        body.read_sleb128();
        break;
      case kCfaValOffset:
        body.read_uleb128();
        break;
      case kCfaExpression:
      case kCfaValExpression: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        uint64_t block_len = body.read_uleb128();
        Reader expr = body.bounded_slice(
            static_cast<std::size_t>(block_len));
        ValidateExpression(expr, *policy.options, policy.register_count);
        break;
      }
      case kCfaDefCfaExpression: {
        uint64_t block_len = body.read_uleb128();
        Reader expr = body.bounded_slice(
            static_cast<std::size_t>(block_len));
        ValidateExpression(expr, *policy.options, policy.register_count);
        break;
      }
      case kCfaGnuArgsSize:
        body.read_uleb128();
        break;
      case kCfaGnuWindowSave:  // same value as AArch64 neg offset (0x2d)
        if (policy.options->architecture == Architecture::kX86_64) {
          break;
        }
        if (policy.options->architecture != Architecture::kAArch64) {
          throw ParseError{ErrorCode::kInvalidInstruction, insn_offset,
                           "opcode 0x2d unsupported on this architecture"};
        }
        {
          uint64_t reg = body.read_uleb128();
          CheckRegister(reg, policy.register_count, insn_offset);
          body.read_uleb128();
        }
        break;
      case kCfaGnuNegativeOffsetExtended: {
        uint64_t reg = body.read_uleb128();
        CheckRegister(reg, policy.register_count, insn_offset);
        body.read_uleb128();
        break;
      }
      default:
        throw ParseError{ErrorCode::kInvalidInstruction, insn_offset,
                         "unknown or unsupported DW_CFA instruction"};
    }
  }
  if (remember_depth != 0) {
    throw ParseError{ErrorCode::kRestoreStateUnderflow, body.abs_offset(),
                     "unbalanced DW_CFA_remember_state at record end"};
  }
}

PointerEncoding MakeEncoding(uint8_t raw) {
  PointerEncoding encoding;
  encoding.raw = raw;
  encoding.application = raw & 0xf0;
  encoding.format = raw & 0x0f;
  encoding.is_omit = raw == kPeOmit;
  return encoding;
}

CieInfo ParseCie(Reader& record, uint64_t record_offset, bool dwarf64,
                 const Options& options,
                 const DecodeContext& decode_context) {
  CieInfo cie;
  cie.offset = record_offset;
  cie.dwarf64 = dwarf64;
  cie.version = record.read_u8();
  if (cie.version != 1 && cie.version != 3) {
    throw ParseError{ErrorCode::kUnknownVersion, record.abs_offset(),
                     "CIE version must be 1 or 3"};
  }
  cie.augmentation = record.read_cstring();

  cie.code_alignment_factor = record.read_uleb128();
  if (cie.code_alignment_factor == 0) {
    throw ParseError{ErrorCode::kInvalidInstruction, record.abs_offset(),
                     "code_alignment_factor must be non-zero"};
  }
  cie.data_alignment_factor = record.read_sleb128();
  if (cie.data_alignment_factor == 0) {
    throw ParseError{ErrorCode::kInvalidInstruction, record.abs_offset(),
                     "data_alignment_factor must be non-zero"};
  }
  uint32_t register_count = RegisterCount(options.architecture);
  if (cie.version == 1) {
    uint64_t ra_register = record.read_u8();
    CheckRegister(ra_register, register_count, record.abs_offset());
    cie.return_address_register = ra_register;
  } else {
    cie.return_address_register = record.read_uleb128();
    CheckRegister(cie.return_address_register, register_count,
                  record.abs_offset());
  }

  // Default FDE encoding when no 'R' augmentation flag is present.
  cie.fde_encoding = MakeEncoding(kPeAbsptr);
  cie.lsda_encoding = MakeEncoding(kPeOmit);
  cie.personality_encoding = MakeEncoding(kPeOmit);

  if (!cie.augmentation.empty()) {
    std::size_t flag_index = 0;
    if (cie.augmentation[0] == 'z') {
      cie.has_augmentation_z = true;
      flag_index = 1;
      uint64_t aug_length = record.read_uleb128();
      Reader aug_data =
          record.bounded_slice(static_cast<std::size_t>(aug_length));
      for (std::size_t i = flag_index; i < cie.augmentation.size(); ++i) {
        char flag = cie.augmentation[i];
        switch (flag) {
          case 'L':
            if (cie.lsda_encoding.raw != kPeOmit) {
              throw ParseError{ErrorCode::kMalformedAugmentation,
                               record.abs_offset(),
                               "duplicate 'L' augmentation flag"};
            }
            cie.lsda_encoding = MakeEncoding(aug_data.read_u8());
            validate_encoding(cie.lsda_encoding.raw, /*permit_omit=*/true,
                              aug_data.abs_offset());
            break;
          case 'R':
            if (cie.fde_encoding.raw != kPeAbsptr) {
              throw ParseError{ErrorCode::kMalformedAugmentation,
                               record.abs_offset(),
                               "duplicate 'R' augmentation flag"};
            }
            cie.fde_encoding = MakeEncoding(aug_data.read_u8());
            validate_encoding(cie.fde_encoding.raw, /*permit_omit=*/false,
                              aug_data.abs_offset());
            break;
          case 'P':
            if (cie.personality_encoding.raw != kPeOmit) {
              throw ParseError{ErrorCode::kMalformedAugmentation,
                               record.abs_offset(),
                               "duplicate 'P' augmentation flag"};
            }
            cie.personality_encoding = MakeEncoding(aug_data.read_u8());
            validate_encoding(cie.personality_encoding.raw,
                              /*permit_omit=*/false, aug_data.abs_offset());
            cie.personality = decode_encoded(
                aug_data, cie.personality_encoding.raw, decode_context);
            break;
          case 'S':
            cie.has_signal_frame_s = true;
            break;
          default:
            throw ParseError{ErrorCode::kUnknownAugmentation,
                             record.abs_offset(),
                             "unknown CIE augmentation flag"};
        }
      }
      if (!aug_data.eof()) {
        throw ParseError{ErrorCode::kRecordNotConsumed, aug_data.abs_offset(),
                         "CIE augmentation data not fully consumed"};
      }
    } else {
      for (char flag : cie.augmentation) {
        if (flag == 'S') {
          cie.has_signal_frame_s = true;
        } else {
          throw ParseError{
              ErrorCode::kMalformedAugmentation, record.abs_offset(),
              "augmentation data flags require a leading 'z'"};
        }
      }
    }
  }

  cie.instructions_offset = record.abs_offset();
  cie.instructions_size = record.remaining();
  InstructionPolicy policy{&options, register_count, cie.fde_encoding,
                           decode_context};
  ValidateInstructions(
      record.bounded_slice(static_cast<std::size_t>(cie.instructions_size)),
      policy);
  if (!record.eof()) {
    throw ParseError{ErrorCode::kRecordNotConsumed, record.abs_offset(),
                     "CIE body not fully consumed"};
  }
  return cie;
}

bool InsideExecutableRanges(uint64_t begin, uint64_t end,
                            const std::vector<ExecutableRange>& ranges) {
  for (const ExecutableRange& range : ranges) {
    if (begin >= range.begin && end <= range.end) {
      return true;
    }
  }
  return false;
}

FdeInfo ParseFde(Reader& record, uint64_t record_offset, bool dwarf64,
                 uint64_t cie_id, uint64_t cie_offset,
                 const std::map<uint64_t, std::size_t>& cie_index,
                 const CieInfo& cie, const Options& options,
                 const DecodeContext& decode_context) {
  FdeInfo fde;
  fde.offset = record_offset;
  fde.dwarf64 = dwarf64;
  (void)dwarf64;
  fde.cie_pointer = cie_id;
  fde.cie_offset = cie_offset;
  if (cie_index.find(fde.cie_offset) == cie_index.end()) {
    throw ParseError{ErrorCode::kInvalidCiePointer, record.abs_offset(),
                     "CIE_pointer does not target a parsed CIE start"};
  }

  fde.pc_begin =
      decode_encoded(record, cie.fde_encoding.raw, decode_context);
  // PC_range is an unsigned absolute size: keep the R format width but drop
  // the application modifier (pcrel would otherwise add a bogus base).
  uint8_t range_encoding =
      static_cast<uint8_t>(kPeAbsptr | cie.fde_encoding.format);
  fde.pc_range = decode_encoded(record, range_encoding, decode_context);

  uint64_t pc_end = 0;
  if (__builtin_add_overflow(fde.pc_begin, fde.pc_range, &pc_end)) {
    throw ParseError{ErrorCode::kPcRangeOverflow, record.abs_offset(),
                     "PC_begin + PC_range wraps the address space"};
  }
  if (!InsideExecutableRanges(fde.pc_begin, pc_end,
                              options.executable_ranges)) {
    throw ParseError{ErrorCode::kPcOutsideText, record.abs_offset(),
                     "FDE code range is outside executable .text"};
  }

  if (cie.has_augmentation_z) {
    uint64_t aug_length = record.read_uleb128();
    Reader aug_data =
        record.bounded_slice(static_cast<std::size_t>(aug_length));
    if (cie.lsda_encoding.raw != kPeOmit) {
      decode_encoded(aug_data, cie.lsda_encoding.raw, decode_context);
    }
    if (!aug_data.eof()) {
      throw ParseError{ErrorCode::kRecordNotConsumed, aug_data.abs_offset(),
                       "FDE augmentation data not fully consumed"};
    }
  }

  fde.instructions_offset = record.abs_offset();
  fde.instructions_size = record.remaining();
  InstructionPolicy policy{&options, RegisterCount(options.architecture),
                           cie.fde_encoding, decode_context};
  ValidateInstructions(
      record.bounded_slice(static_cast<std::size_t>(fde.instructions_size)),
      policy);
  if (!record.eof()) {
    throw ParseError{ErrorCode::kRecordNotConsumed, record.abs_offset(),
                     "FDE body not fully consumed"};
  }
  return fde;
}

bool RangesOverlap(uint64_t begin_a, uint64_t end_a, uint64_t begin_b,
                   uint64_t end_b) {
  return begin_a < end_b && begin_b < end_a;
}

}  // namespace

Report AnalyzeEhFrame(const uint8_t* data, std::size_t size,
                      const Options& options) {
  Report report;
  if (data == nullptr && size != 0) {
    report.error = {ErrorCode::kTruncatedRecord, 0, "null section buffer"};
    return report;
  }
  Reader section(data, size, 0);
  DecodeContext decode_context{options.text_base, options.data_base};
  std::map<uint64_t, std::size_t> cie_index;

  try {
    while (!section.eof()) {
      uint64_t record_offset = section.abs_offset();
      uint32_t initial_length = section.read_u32();
      bool dwarf64 = false;
      uint64_t body_length = 0;
      if (initial_length == 0xffffffffu) {
        dwarf64 = true;
        body_length = section.read_u64();
        if (body_length == 0) {
          throw ParseError{ErrorCode::kUnsupportedLength, section.abs_offset(),
                           "DWARF64 length of zero is reserved"};
        }
      } else if (initial_length == 0) {
        if (options.reject_trailing_data && !section.eof()) {
          throw ParseError{ErrorCode::kTrailingData, section.abs_offset(),
                           "non-zero data follows the zero terminator"};
        }
        break;
      } else {
        body_length = initial_length;
      }

      std::size_t id_width = dwarf64 ? sizeof(uint64_t) : sizeof(uint32_t);
      if (body_length < id_width || body_length > section.remaining()) {
        throw ParseError{ErrorCode::kTruncatedRecord, record_offset,
                         "record length exceeds the section bounds"};
      }
      Reader record =
          section.bounded_slice(static_cast<std::size_t>(body_length));
      // The record body begins immediately after the length prefix, so the
      // field's absolute section offset is record_offset plus the prefix size.
      uint64_t pointer_field_absolute = record.abs_offset();
      uint64_t cie_id = dwarf64 ? record.read_u64() : record.read_u32();

      if (cie_id == 0) {
        CieInfo cie =
            ParseCie(record, record_offset, dwarf64, options,
                     decode_context);
        cie_index.emplace(cie.offset, report.cies.size());
        report.cies.push_back(std::move(cie));
      } else {
        if (cie_id > pointer_field_absolute) {
          throw ParseError{ErrorCode::kInvalidCieOffset,
                           pointer_field_absolute,
                           "CIE_id back-reference underflows the section"};
        }
        // The CIE_id is a backward distance from the CIE_pointer field to the
        // referenced CIE's length prefix, expressed in section-relative bytes.
        uint64_t target = pointer_field_absolute - cie_id;
        auto found = cie_index.find(target);
        if (found == cie_index.end()) {
          throw ParseError{ErrorCode::kInvalidCiePointer,
                           pointer_field_absolute,
                           "CIE_pointer does not target a parsed CIE start"};
        }
        const CieInfo& cie = report.cies[found->second];
        FdeInfo fde = ParseFde(record, record_offset, dwarf64, cie_id, target,
                               cie_index, cie, options, decode_context);

        uint64_t new_end = fde.pc_begin + fde.pc_range;
        for (const FdeInfo& existing : report.fdes) {
          uint64_t existing_end = existing.pc_begin + existing.pc_range;
          if (fde.pc_range != 0 && existing.pc_range != 0 &&
              RangesOverlap(existing.pc_begin, existing_end, fde.pc_begin,
                            new_end)) {
            throw ParseError{ErrorCode::kOverlappingFdeRanges, fde.offset,
                             "FDE code ranges overlap"};
          }
        }
        report.fdes.push_back(std::move(fde));
      }
      if (!record.eof()) {
        throw ParseError{ErrorCode::kRecordNotConsumed, record.abs_offset(),
                         "record body not fully consumed"};
      }
    }
  } catch (const ParseError& error) {
    report.error.code = error.code;
    report.error.offset = error.offset;
    report.error.message = error.message;
  }
  return report;
}

const char* ErrorCodeName(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::kOk:
      return "Ok";
    case ErrorCode::kTruncatedRecord:
      return "TruncatedRecord";
    case ErrorCode::kUnsupportedLength:
      return "UnsupportedLength";
    case ErrorCode::kUnknownVersion:
      return "UnknownVersion";
    case ErrorCode::kMalformedAugmentation:
      return "MalformedAugmentation";
    case ErrorCode::kUnknownAugmentation:
      return "UnknownAugmentation";
    case ErrorCode::kInvalidPointerEncoding:
      return "InvalidPointerEncoding";
    case ErrorCode::kInvalidCiePointer:
      return "InvalidCiePointer";
    case ErrorCode::kInvalidCieOffset:
      return "InvalidCieOffset";
    case ErrorCode::kInvalidAddressSize:
      return "InvalidAddressSize";
    case ErrorCode::kPcRangeOverflow:
      return "PcRangeOverflow";
    case ErrorCode::kPcOutsideText:
      return "PcOutsideText";
    case ErrorCode::kOverlappingFdeRanges:
      return "OverlappingFdeRanges";
    case ErrorCode::kInvalidInstruction:
      return "InvalidInstruction";
    case ErrorCode::kRegisterOutOfRange:
      return "RegisterOutOfRange";
    case ErrorCode::kRestoreStateUnderflow:
      return "RestoreStateUnderflow";
    case ErrorCode::kStateStackOverflow:
      return "StateStackOverflow";
    case ErrorCode::kExpressionBlocked:
      return "ExpressionBlocked";
    case ErrorCode::kExpressionJump:
      return "ExpressionJump";
    case ErrorCode::kExpressionStackOverflow:
      return "ExpressionStackOverflow";
    case ErrorCode::kExpressionNotWhitelisted:
      return "ExpressionNotWhitelisted";
    case ErrorCode::kExpressionTruncated:
      return "ExpressionTruncated";
    case ErrorCode::kRecordNotConsumed:
      return "RecordNotConsumed";
    case ErrorCode::kTrailingData:
      return "TrailingData";
    case ErrorCode::kLeb128TooLong:
      return "Leb128TooLong";
  }
  return "Unknown";
}

}  // namespace ehframe_safety
