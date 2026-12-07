// ljbcscan implementation: streaming parser + static validator.

#include "ljbcscan/ljbc_scan.hpp"

#include "ljbc_opcodes.hpp"
#include "ljbc_proto_stack.hpp"
#include "ljbc_uleb.hpp"

#include <algorithm>
#include <cinttypes>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <utility>

namespace ljbcscan {

using detail::decode_uleb32;
using detail::decode_uleb33;
using detail::OpDesc;
using detail::OpMode;
using detail::ProtoStack;
using detail::UlebStatus;
using detail::opcode_desc;
using detail::ins_a;
using detail::ins_b;
using detail::ins_c;
using detail::ins_d;
using detail::ins_op;

const char* code_name(Code code) {
  switch (code) {
    case Code::None: return "NONE";
    case Code::BadMagic: return "BAD_MAGIC";
    case Code::TruncatedHeader: return "TRUNCATED_HEADER";
    case Code::BadVersion: return "BAD_VERSION";
    case Code::BadFlags: return "BAD_FLAGS";
    case Code::TruncatedStream: return "TRUNCATED_STREAM";
    case Code::TrailingData: return "TRAILING_DATA";
    case Code::UlebTooLong: return "ULEB_TOO_LONG";
    case Code::UlebOverflow: return "ULEB_OVERFLOW";
    case Code::UlebNonCanonical: return "ULEB_NONCANONICAL";
    case Code::CountInvalid: return "COUNT_INVALID";
    case Code::LengthProductOverflow: return "LENGTH_PRODUCT_OVERFLOW";
    case Code::ProtoDepthLimit: return "PROTO_DEPTH_LIMIT";
    case Code::TooManyProtos: return "TOO_MANY_PROTOS";
    case Code::ProtoStackUnderflow: return "PROTO_STACK_UNDERFLOW";
    case Code::ProtoStackResidual: return "PROTO_STACK_RESIDUAL";
    case Code::BadOpcode: return "BAD_OPCODE";
    case Code::RegisterOutOfRange: return "REGISTER_OUT_OF_RANGE";
    case Code::UpvalueOutOfRange: return "UPVALUE_OUT_OF_RANGE";
    case Code::ConstIndexOutOfRange: return "CONST_INDEX_OUT_OF_RANGE";
    case Code::JumpOutOfRange: return "JUMP_OUT_OF_RANGE";
    case Code::JumpTargetInvalid: return "JUMP_TARGET_INVALID";
    case Code::DebugInfoTruncated: return "DEBUG_INFO_TRUNCATED";
  }
  return "UNKNOWN_CODE";
}

const char* severity_name(Severity severity) {
  switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARNING";
    case Severity::Error: return "ERROR";
  }
  return "UNKNOWN";
}

namespace {

std::string json_escape(const std::string& value) {
  std::string out;
  out.reserve(value.size() + 8);
  for (char ch : value) {
    unsigned char uc = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (uc < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", uc);
          out += buf;
        } else {
          out.push_back(ch);
        }
    }
  }
  return out;
}

std::string to_hex(uint32_t value, int width = 8) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%0*" PRIx32, width, value);
  return std::string(buf);
}

} // namespace

std::string Finding::toJson() const {
  std::ostringstream os;
  os << '{';
  os << "\"code\":\"" << code_name << '\"';
  os << ",\"severity\":\"" << severity_name(severity) << '\"';
  os << ",\"message\":\"" << json_escape(message) << '\"';
  os << ",\"offset\":" << offset;
  os << ",\"proto_depth\":" << proto_depth;
  os << ",\"proto_path\":\"" << json_escape(proto_path) << '\"';
  if (pc != UINT32_MAX) {
    os << ",\"pc\":" << pc;
    os << ",\"instruction\":\"0x" << to_hex(instruction) << '\"';
  }
  if (!operand.empty()) os << ",\"operand\":\"" << json_escape(operand) << '\"';
  if (!table.empty()) os << ",\"table\":\"" << json_escape(table) << '\"';
  os << ",\"actual\":" << actual;
  os << ",\"limit\":" << limit;
  os << '}';
  return os.str();
}

std::string Finding::toString() const {
  std::ostringstream os;
  os << '[' << severity_name(severity) << "] " << code_name;
  os << " at offset 0x" << to_hex(static_cast<uint32_t>(offset), 4)
     << " (" << offset << ')';
  if (!proto_path.empty()) os << " in " << proto_path;
  if (pc != UINT32_MAX) {
    os << " pc=" << pc << " ins=0x" << to_hex(instruction);
    if (!operand.empty()) os << " operand " << operand;
  }
  if (!table.empty()) os << " [" << table << ']';
  os << ": " << message;
  if (actual != 0 || limit != 0) {
    os << " (actual=" << actual << ", limit=" << limit << ')';
  }
  return os.str();
}

const Finding* ScanReport::first(Code wanted) const {
  for (const Finding& finding : findings) {
    if (finding.code == wanted) return &finding;
  }
  return nullptr;
}

bool ScanReport::has(Code wanted) const { return first(wanted) != nullptr; }

size_t ScanReport::count(Code wanted) const {
  size_t n = 0;
  for (const Finding& finding : findings) {
    if (finding.code == wanted) ++n;
  }
  return n;
}

bool ScanReport::has_errors() const {
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Error) return true;
  }
  return false;
}

size_t ScanReport::error_count() const {
  size_t n = 0;
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Error) ++n;
  }
  return n;
}

size_t ScanReport::warning_count() const {
  size_t n = 0;
  for (const Finding& finding : findings) {
    if (finding.severity == Severity::Warning) ++n;
  }
  return n;
}

std::string ScanReport::toJson() const {
  std::ostringstream os;
  os << '{'
     << "\"tool\":\"ljbcscan\","
     << "\"format\":\"luajit-2x-bytecode\","
     << "\"parsed\":" << (parsed ? "true" : "false") << ','
     << "\"aborted\":" << (aborted ? "true" : "false") << ','
     << "\"input_size\":" << input_size << ','
     << "\"bytes_consumed\":" << bytes_consumed << ','
     << "\"header\":{"
     << "\"version\":" << static_cast<unsigned>(header.version) << ','
     << "\"flags\":" << static_cast<unsigned>(header.flags) << ','
     << "\"big_endian\":" << (header.big_endian ? "true" : "false") << ','
     << "\"stripped\":" << (header.stripped ? "true" : "false") << ','
     << "\"ffi\":" << (header.ffi ? "true" : "false") << ','
     << "\"fr2\":" << (header.fr2 ? "true" : "false") << ','
     << "\"chunkname\":\"" << json_escape(header.chunkname) << "\""
     << "},\"stats\":{"
     << "\"protos\":" << protos.size() << ','
     << "\"max_depth\":" << max_depth_reached << ','
     << "\"stack_pushes\":" << proto_push_count << ','
     << "\"stack_pops\":" << proto_pop_count << ','
     << "\"errors\":" << error_count() << ','
     << "\"warnings\":" << warning_count()
     << "},\"findings\":[";
  for (size_t i = 0; i < findings.size(); ++i) {
    if (i) os << ',';
    os << findings[i].toJson();
  }
  os << "],\"protos\":[";
  for (size_t i = 0; i < protos.size(); ++i) {
    const ProtoRecord& p = protos[i];
    if (i) os << ',';
    os << '{'
       << "\"depth\":" << p.depth << ','
       << "\"path\":\"" << json_escape(p.path) << "\","
       << "\"body_offset\":" << p.body_offset << ','
       << "\"body_end\":" << p.body_end << ','
       << "\"numparams\":" << p.numparams << ','
       << "\"framesize\":" << p.framesize << ','
       << "\"sizeuv\":" << p.sizeuv << ','
       << "\"sizekgc\":" << p.sizekgc << ','
       << "\"sizekn\":" << p.sizekn << ','
       << "\"sizebc\":" << p.sizebc << ','
       << "\"child_protos\":" << p.child_protos
       << '}';
  }
  os << "]}";
  return os.str();
}

std::string ScanReport::toText() const {
  std::ostringstream os;
  os << "ljbcscan report: " << findings.size() << " alert(s), "
     << error_count() << " error(s), " << warning_count() << " warning(s), "
     << protos.size() << " prototype(s)\n";
  for (const Finding& finding : findings) {
    os << finding.toString() << '\n';
  }
  return os.str();
}

namespace {

constexpr uint8_t kDumpHead1 = 0x1B;
constexpr uint8_t kDumpHead2 = 'L';
constexpr uint8_t kDumpHead3 = 'J';
constexpr uint8_t kFlagBe = 0x01;
constexpr uint8_t kFlagStrip = 0x02;
constexpr uint8_t kFlagFfi = 0x04;
constexpr uint8_t kFlagFr2 = 0x08;
constexpr uint8_t kFlagKnownMask =
    kFlagBe | kFlagStrip | kFlagFfi | kFlagFr2;

constexpr uint32_t kKgcChild = 0;
constexpr uint32_t kKgcTab = 1;
constexpr uint32_t kKgcI64 = 2;
constexpr uint32_t kKgcU64 = 3;
constexpr uint32_t kKgcComplex = 4;
constexpr uint32_t kKgcStr = 5;

enum class Phase : uint8_t {
  Header,
  Instructions,
  Upvalues,
  Kgc,
  Knum,
  Debug,
  Finish
};

struct Frame {
  ProtoRecord rec;
  std::vector<uint32_t> insns;
  Phase phase = Phase::Header;
  uint32_t kgc_index = 0;
  uint32_t kn_index = 0;
  uint64_t bc_offset = 0;
};

class Scanner : public detail::FindingSink {
public:
  Scanner(const uint8_t* data, size_t size, const ScanOptions& options,
          ScanReport& report)
      : data_(data), size_(size), options_(options), report_(report),
        stack_guard_(Severity::Error) {}

  void add(Finding finding) override {
    report_.findings.push_back(std::move(finding));
  }

  void run() {
    report_.input_size = static_cast<uint64_t>(size_);
    if (!parse_header()) {
      report_.aborted = true;
      return;
    }
    report_.parsed = true;

    Frame root;
    root.rec.depth = 0;
    root.rec.path = "root";
    stack_.push_back(std::move(root));
    stack_guard_.push(0, "root");
    uint64_t proto_count = 1;

    while (!abort_ && !stack_.empty()) {
      Frame& frame = stack_.back();
      switch (frame.phase) {
        case Phase::Header:
          step_header(frame);
          break;
        case Phase::Instructions:
          step_instructions(frame);
          break;
        case Phase::Upvalues:
          step_upvalues(frame);
          break;
        case Phase::Kgc:
          step_kgc(frame, proto_count);
          break;
        case Phase::Knum:
          step_knum(frame);
          break;
        case Phase::Debug:
          step_debug(frame);
          break;
        case Phase::Finish:
          finish_frame(frame);
          break;
      }
    }

    report_.proto_push_count = stack_guard_.push_count();
    report_.proto_pop_count = stack_guard_.pop_count();
    report_.max_depth_reached = stack_guard_.max_depth();

    if (abort_) {
      report_.aborted = true;
      add_residual_if_needed();
      return;
    }

    if (pos_ < size_) {
      emit(Code::TrailingData, Severity::Error, pos_, 0, "root",
           "unexpected bytes after the root prototype body", UINT32_MAX,
           nullptr);
    }
    report_.bytes_consumed = static_cast<uint64_t>(pos_);
  }

private:
  const uint8_t* data_;
  size_t size_;
  ScanOptions options_;
  ScanReport& report_;

  size_t pos_ = 0;
  bool abort_ = false;
  Code last_fatal_ = Code::None;

  std::vector<Frame> stack_;
  ProtoStack stack_guard_;

  bool remaining(size_t need) const { return need <= size_ - pos_; }

  static uint32_t load_le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
  }

  static uint32_t load_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
  }

  void emit(Code code, Severity severity, uint64_t offset, uint32_t depth,
            const std::string& path, std::string message, uint32_t pc,
            const Finding* template_hint) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.code_name = code_name(code);
    finding.message = std::move(message);
    finding.offset = offset;
    finding.proto_depth = depth;
    finding.proto_path = path;
    if (template_hint != nullptr) {
      finding.pc = template_hint->pc;
      finding.instruction = template_hint->instruction;
      finding.operand = template_hint->operand;
      finding.table = template_hint->table;
      finding.actual = template_hint->actual;
      finding.limit = template_hint->limit;
    } else if (pc != UINT32_MAX) {
      finding.pc = pc;
    }
    add(std::move(finding));
    if (severity == Severity::Error) {
      abort_ = true;
      last_fatal_ = code;
    }
  }

  // Emit a detailed operand/const/jump finding without aborting the walk.
  void emit_soft(Finding finding) {
    finding.code_name = code_name(finding.code);
    add(std::move(finding));
  }

  bool parse_header() {
    if (size_ < 3 || data_[0] != kDumpHead1 || data_[1] != kDumpHead2 ||
        data_[2] != kDumpHead3) {
      emit(Code::BadMagic, Severity::Error, 0, 0, "",
           "expected LuaJIT bytecode magic bytes 0x1B 'L' 'J'",
           UINT32_MAX, nullptr);
      return false;
    }
    if (size_ < 5) {
      emit(Code::TruncatedHeader, Severity::Error,
           static_cast<uint64_t>(size_), 0, "",
           "header truncated: need version and flags bytes after magic",
           UINT32_MAX, nullptr);
      return false;
    }

    uint8_t version = data_[3];
    uint8_t flags = data_[4];
    pos_ = 5;

    HeaderInfo& header = report_.header;
    header.version = version;
    header.flags = flags;
    header.big_endian = (flags & kFlagBe) != 0;
    header.stripped = (flags & kFlagStrip) != 0;
    header.ffi = (flags & kFlagFfi) != 0;
    header.fr2 = (flags & kFlagFr2) != 0;

    if (version != 1 && version != 2) {
      // The core body layout is identical across v1/v2; keep parsing but flag
      // the unknown compatibility version.
      emit(Code::BadVersion, Severity::Warning, 3, 0, "header",
           "unexpected LuaJIT bytecode version " + std::to_string(version) +
               " (supported: 1, 2)",
           UINT32_MAX, nullptr);
    }
    if ((flags & ~kFlagKnownMask) != 0) {
      emit(Code::BadFlags, Severity::Error, 4, 0, "header",
           "unknown/reserved flag bits 0x" +
               to_hex(flags & ~kFlagKnownMask, 2) + " in flags 0x" +
               to_hex(flags, 2) + " (known mask 0x0F: BE/STRIP/FFI/FR2)",
           UINT32_MAX, nullptr);
      return false;
    }

    if (!header.stripped) {
      uint64_t start = pos_;
      UlebResultLike u = read_uleb_raw();
      if (u.status != UlebStatus::Ok) {
        emit_uleb_failure(u, start, 0, "header", "chunkname length");
        return false;
      }
      uint32_t name_len = static_cast<uint32_t>(u.value);
      pos_ += u.bytes;
      if (!remaining(name_len)) {
        emit(Code::TruncatedStream, Severity::Error, pos_, 0, "header",
             "truncated chunkname: need " + std::to_string(name_len) +
                 " byte(s), have " + std::to_string(size_ - pos_),
             UINT32_MAX, nullptr);
        return false;
      }
      header.chunkname.assign(reinterpret_cast<const char*>(data_ + pos_),
                              name_len);
      pos_ += name_len;
    }
    header.header_bytes = static_cast<size_t>(pos_);
    return true;
  }

  struct UlebResultLike {
    UlebStatus status = UlebStatus::Truncated;
    uint64_t value = 0;
    size_t bytes = 0;
  };

  UlebResultLike read_uleb_raw() {
    UlebResultLike out;
    auto raw = decode_uleb32(data_ + pos_, data_ + size_,
                              options_.strict_canonical_uleb);
    out.status = raw.status;
    out.value = raw.value;
    out.bytes = raw.bytes;
    return out;
  }

  void emit_uleb_failure(const UlebResultLike& u, uint64_t start,
                         uint32_t depth, const std::string& path,
                         const char* what) {
    Code code = Code::TruncatedStream;
    const char* reason = "truncated ULEB128 encoding";
    switch (u.status) {
      case UlebStatus::Ok: break;
      case UlebStatus::Truncated:
        code = Code::TruncatedStream;
        reason = "truncated ULEB128 encoding";
        break;
      case UlebStatus::TooLong:
        code = Code::UlebTooLong;
        reason = "ULEB128 encoding too long (shift would reach/pass 32 bits)";
        break;
      case UlebStatus::Overflow:
        code = Code::UlebOverflow;
        reason = "ULEB128 value exceeds the 32-bit target width";
        break;
      case UlebStatus::NonCanonical:
        code = Code::UlebNonCanonical;
        reason = "non-canonical/overlong ULEB128 encoding (redundant groups)";
        break;
    }
    emit(code, Severity::Error, start, depth, path,
         std::string("while decoding ") + what + ": " + reason,
         UINT32_MAX, nullptr);
  }

  bool read_count(Frame& frame, const char* what, uint32_t& out) {
    uint64_t start = pos_;
    UlebResultLike u = read_uleb_raw();
    if (u.status != UlebStatus::Ok) {
      emit_uleb_failure(u, start, frame.rec.depth, frame.rec.path, what);
      return false;
    }
    out = static_cast<uint32_t>(u.value);
    pos_ += u.bytes;
    return true;
  }

  bool consume_bytes(Frame& frame, uint64_t length, const char* what) {
    if (!remaining(static_cast<size_t>(length))) {
      emit(Code::TruncatedStream, Severity::Error, pos_, frame.rec.depth,
           frame.rec.path,
           std::string("truncated ") + what + ": need " +
               std::to_string(length) + " byte(s), have " +
               std::to_string(size_ - pos_),
           UINT32_MAX, nullptr);
      return false;
    }
    pos_ += static_cast<size_t>(length);
    return true;
  }

  // Check count * stride for 32-bit table-byte product overflow and the
  // scanner resource cap.
  bool check_table_product(Frame& frame, uint64_t count, uint32_t stride,
                          const char* what) {
    uint64_t product = count * static_cast<uint64_t>(stride);
    if (product > std::numeric_limits<uint32_t>::max()) {
      Finding finding;
      finding.code = Code::LengthProductOverflow;
      finding.severity = Severity::Error;
      finding.code_name = code_name(Code::LengthProductOverflow);
      finding.message = std::string("table length product overflow for ") +
                        what + ": " + std::to_string(count) + " * " +
                        std::to_string(stride) + " = " +
                        std::to_string(product) + " exceeds 32-bit byte size";
      finding.offset = pos_;
      finding.proto_depth = frame.rec.depth;
      finding.proto_path = frame.rec.path;
      finding.table = what;
      finding.actual = product;
      finding.limit = std::numeric_limits<uint32_t>::max();
      emit_soft(finding);
      abort_ = true;
      last_fatal_ = Code::LengthProductOverflow;
      return false;
    }
    if (product > options_.max_declared_table_bytes) {
      Finding finding;
      finding.code = Code::LengthProductOverflow;
      finding.severity = Severity::Error;
      finding.code_name = code_name(Code::LengthProductOverflow);
      finding.message = std::string("declared table too large for ") + what +
                        ": " + std::to_string(product) + " byte(s) exceeds cap " +
                        std::to_string(options_.max_declared_table_bytes);
      finding.offset = pos_;
      finding.proto_depth = frame.rec.depth;
      finding.proto_path = frame.rec.path;
      finding.table = what;
      finding.actual = product;
      finding.limit = options_.max_declared_table_bytes;
      emit_soft(finding);
      abort_ = true;
      last_fatal_ = Code::LengthProductOverflow;
      return false;
    }
    return true;
  }

  void step_header(Frame& frame) {
    frame.rec.body_offset = pos_;
    uint32_t numparams = 0;
    uint32_t framesize = 0;
    uint32_t sizeuv = 0;
    uint32_t sizekgc = 0;
    uint32_t sizekn = 0;
    uint32_t sizebc = 0;

    if (!read_count(frame, "numparams", numparams)) return;
    if (!read_count(frame, "framesize", framesize)) return;
    if (!read_count(frame, "sizeuv", sizeuv)) return;
    if (!read_count(frame, "sizekgc", sizekgc)) return;
    if (!read_count(frame, "sizekn", sizekn)) return;
    if (!read_count(frame, "sizebc", sizebc)) return;

    frame.rec.numparams = numparams;
    frame.rec.framesize = framesize;
    frame.rec.sizeuv = sizeuv;
    frame.rec.sizekgc = sizekgc;
    frame.rec.sizekn = sizekn;
    frame.rec.sizebc = sizebc;

    if (sizebc == 0) {
      emit(Code::CountInvalid, Severity::Error, frame.rec.body_offset,
           frame.rec.depth, frame.rec.path,
           "sizebc must be at least 1 (the first instruction is the FUNC* "
           "header)",
           UINT32_MAX, nullptr);
      return;
    }
    if (!check_table_product(frame, sizebc, 4, "bytecode array (sizebc*4)"))
      return;

    frame.phase = Phase::Instructions;
  }

  void step_instructions(Frame& frame) {
    uint64_t byte_length = uint64_t(frame.rec.sizebc) * 4u;
    if (!consume_bytes(frame, byte_length, "32-bit instruction array")) return;

    frame.bc_offset = pos_ - static_cast<size_t>(byte_length);
    frame.insns.resize(frame.rec.sizebc);
    bool big_endian = report_.header.big_endian;
    for (uint32_t i = 0; i < frame.rec.sizebc; ++i) {
      const uint8_t* p = data_ + frame.bc_offset + uint64_t(i) * 4;
      frame.insns[i] = big_endian ? load_be32(p) : load_le32(p);
    }
    validate_instructions(frame);
    frame.phase = Phase::Upvalues;
  }

  void step_upvalues(Frame& frame) {
    if (!consume_bytes(frame, frame.rec.sizeuv, "upvalue descriptor table"))
      return;
    frame.phase = Phase::Kgc;
  }

  bool skip_ktab_value(Frame& frame) {
    uint32_t tag = 0;
    if (!read_count(frame, "template table value tag", tag)) return false;
    if (tag >= kKgcStr) {
      return consume_bytes(frame, uint64_t(tag) - kKgcStr,
                           "template table string");
    }
    switch (tag) {
      case 0: // BCDUMP_KTAB_NIL
      case 1: // BCDUMP_KTAB_FALSE
      case 2: // BCDUMP_KTAB_TRUE
        return true;
      case 3: { // BCDUMP_KTAB_INT
        uint32_t value = 0;
        return read_count(frame, "template table integer", value);
      }
      case 4: { // BCDUMP_KTAB_NUM: two ULEB32 words
        uint32_t lo = 0;
        uint32_t hi = 0;
        if (!read_count(frame, "template table number lo", lo)) return false;
        return read_count(frame, "template table number hi", hi);
      }
      default:
        return true;
    }
  }

  void step_kgc(Frame& frame, uint64_t& proto_count) {
    uint32_t index = frame.kgc_index;
    if (index >= frame.rec.sizekgc) {
      frame.phase = Phase::Knum;
      return;
    }
    uint64_t tag_start = pos_;
    UlebResultLike tag = read_uleb_raw();
    if (tag.status != UlebStatus::Ok) {
      emit_uleb_failure(tag, tag_start, frame.rec.depth, frame.rec.path,
                        "KGC constant tag");
      return;
    }
    uint32_t kind = static_cast<uint32_t>(tag.value);
    pos_ += tag.bytes;

    if (kind == kKgcChild) {
      uint32_t child_depth = frame.rec.depth + 1;
      std::string child_path = frame.rec.path + "/kgc[" +
                               std::to_string(index) + "].child";
      if (child_depth > options_.max_proto_depth) {
        Finding finding;
        finding.code = Code::ProtoDepthLimit;
        finding.severity = Severity::Error;
        finding.code_name = code_name(Code::ProtoDepthLimit);
        finding.message =
            "nested KGC_CHILD prototype depth " +
            std::to_string(child_depth) + " exceeds max_proto_depth " +
            std::to_string(options_.max_proto_depth) +
            " (nesting bomb blocked)";
        finding.offset = tag_start;
        finding.proto_depth = child_depth;
        finding.proto_path = child_path;
        finding.table = "proto-stack";
        finding.actual = child_depth;
        finding.limit = options_.max_proto_depth;
        emit_soft(finding);
        abort_ = true;
        last_fatal_ = Code::ProtoDepthLimit;
        return;
      }
      if (proto_count >= options_.max_proto_count) {
        emit(Code::TooManyProtos, Severity::Error, tag_start, child_depth,
             child_path,
             "prototype count exceeds max_proto_count " +
                 std::to_string(options_.max_proto_count),
             UINT32_MAX, nullptr);
        return;
      }
      ++proto_count;
      ++frame.rec.child_protos;
      frame.kgc_index = index + 1;

      Frame child;
      child.rec.depth = child_depth;
      child.rec.path = child_path;
      stack_.push_back(std::move(child));
      stack_guard_.push(child_depth, child_path);
      return; // next iteration walks the child body
    }

    switch (kind) {
      case kKgcTab: {
        uint32_t array_count = 0;
        uint32_t hash_count = 0;
        if (!read_count(frame, "template table array count", array_count))
          return;
        if (!read_count(frame, "template table hash count", hash_count))
          return;
        for (uint32_t i = 0; i < array_count && !abort_; ++i) {
          if (!skip_ktab_value(frame)) return;
        }
        for (uint32_t i = 0; i < hash_count && !abort_; ++i) {
          if (!skip_ktab_value(frame)) return; // key
          if (!skip_ktab_value(frame)) return; // value
        }
        break;
      }
      case kKgcI64:
      case kKgcU64:
        if (!consume_bytes(frame, 8, "64-bit cdata constant")) return;
        break;
      case kKgcComplex:
        if (!consume_bytes(frame, 16, "complex cdata constant")) return;
        break;
      default:
        // kind >= BCDUMP_KGC_STR: string length = kind - 5.
        if (kind < kKgcStr) {
          emit(Code::CountInvalid, Severity::Error, tag_start,
               frame.rec.depth, frame.rec.path,
               "invalid KGC tag " + std::to_string(kind), UINT32_MAX,
               nullptr);
          return;
        }
        if (!consume_bytes(frame, uint64_t(kind) - kKgcStr,
                           "KGC string constant"))
          return;
        break;
    }

    if (abort_) return;
    frame.kgc_index = index + 1;
    if (frame.kgc_index >= frame.rec.sizekgc) frame.phase = Phase::Knum;
  }

  void step_knum(Frame& frame) {
    uint32_t index = frame.kn_index;
    if (index >= frame.rec.sizekn) {
      frame.phase = Phase::Debug;
      return;
    }
    uint64_t start = pos_;
    auto low = decode_uleb33(data_ + pos_, data_ + size_,
                             options_.strict_canonical_uleb);
    if (low.status != UlebStatus::Ok) {
      UlebResultLike wrapped{low.status, static_cast<uint64_t>(low.lo),
                              low.bytes};
      emit_uleb_failure(wrapped, start, frame.rec.depth, frame.rec.path,
                        "ULEB128_33 numeric constant low word");
      return;
    }
    pos_ += low.bytes;
    if (low.is_number) {
      UlebResultLike high = read_uleb_raw();
      if (high.status != UlebStatus::Ok) {
        emit_uleb_failure(high, pos_, frame.rec.depth, frame.rec.path,
                         "numeric constant high word");
        return;
      }
      pos_ += high.bytes;
    }
    frame.kn_index = index + 1;
    if (frame.kn_index >= frame.rec.sizekn) frame.phase = Phase::Debug;
  }

  void step_debug(Frame& frame) {
    if (report_.header.stripped) {
      frame.phase = Phase::Finish;
      return;
    }
    // Best-effort decode of the classic non-stripped debug tail:
    // firstline ULEB, numline ULEB, compressed line map
    // (sizebc-1) entries of width 1/2/4, local var records
    // (count ULEB; name-len ULEB + name; startpc ULEB; endpc ULEB) and
    // sizeuv upvalue names (name-len ULEB + name).
    uint32_t firstline = 0;
    uint32_t numline = 0;
    if (!read_count(frame, "debug firstline", firstline) ||
        !read_count(frame, "debug numline", numline)) {
      downgrade_debug_failure(frame);
      return;
    }
    if (numline != 0) {
      uint32_t width = numline < 256 ? 1 : (numline < 65536 ? 2 : 4);
      uint64_t line_bytes = uint64_t(frame.rec.sizebc - 1) * width;
      if (!consume_bytes(frame, line_bytes, "debug line map")) {
        downgrade_debug_failure(frame);
        return;
      }
    }
    uint32_t nvar = 0;
    if (!read_count(frame, "debug local variable count", nvar)) {
      downgrade_debug_failure(frame);
      return;
    }
    for (uint32_t i = 0; i < nvar; ++i) {
      uint32_t name_len = 0;
      uint32_t startpc = 0;
      uint32_t endpc = 0;
      if (!read_count(frame, "debug variable name length", name_len) ||
          !consume_bytes(frame, name_len, "debug variable name") ||
          !read_count(frame, "debug variable startpc", startpc) ||
          !read_count(frame, "debug variable endpc", endpc)) {
        downgrade_debug_failure(frame);
        return;
      }
    }
    for (uint32_t i = 0; i < frame.rec.sizeuv; ++i) {
      uint32_t name_len = 0;
      if (!read_count(frame, "debug upvalue name length", name_len) ||
          !consume_bytes(frame, name_len, "debug upvalue name")) {
        downgrade_debug_failure(frame);
        return;
      }
    }
    frame.phase = Phase::Finish;
  }

  void downgrade_debug_failure(Frame& frame) {
    // The generic helpers already emitted a precise ULEB/truncation alert;
    // annotate the debug section class with a dedicated finding as well.
    Finding finding;
    finding.code = Code::DebugInfoTruncated;
    finding.severity = Severity::Error;
    finding.code_name = code_name(Code::DebugInfoTruncated);
    finding.message = "non-stripped debug information tail is truncated or "
                      "malformed";
    finding.offset = pos_;
    finding.proto_depth = frame.rec.depth;
    finding.proto_path = frame.rec.path;
    emit_soft(finding);
    abort_ = true;
    last_fatal_ = Code::DebugInfoTruncated;
  }

  void finish_frame(Frame& frame) {
    frame.rec.body_end = static_cast<uint64_t>(pos_);
    report_.protos.push_back(frame.rec);
    stack_guard_.pop(this, static_cast<uint64_t>(pos_));
    stack_.pop_back();
  }

  void add_residual_if_needed() {
    if (stack_.empty()) return;
    bool structural =
        last_fatal_ == Code::TruncatedStream ||
        last_fatal_ == Code::UlebTooLong ||
        last_fatal_ == Code::UlebOverflow ||
        last_fatal_ == Code::UlebNonCanonical ||
        last_fatal_ == Code::LengthProductOverflow ||
        last_fatal_ == Code::CountInvalid ||
        last_fatal_ == Code::DebugInfoTruncated;
    if (!structural) return;

    std::string paths;
    for (size_t i = 0; i < stack_.size(); ++i) {
      if (i) paths += " | ";
      paths += stack_[i].rec.path;
    }
    const Frame& deepest = stack_.back();
    Finding finding;
    finding.code = Code::ProtoStackResidual;
    finding.severity = Severity::Error;
    finding.code_name = code_name(Code::ProtoStackResidual);
    finding.message =
        "prototype stack left " + std::to_string(stack_.size()) +
        " unpaired prototype frame(s) at end of input: " + paths;
    finding.offset = pos_;
    finding.proto_depth = deepest.rec.depth;
    finding.proto_path = deepest.rec.path;
    finding.table = "proto-stack";
    finding.actual = stack_.size();
    finding.limit = 0;
    emit_soft(finding);
  }

  // ----- instruction validation -------------------------------------------

  void add_operand_finding(Frame& frame, Code code, const std::string& table,
                           const char* slot, uint32_t pc, uint32_t ins,
                           uint64_t offset, uint64_t actual, uint64_t limit) {
    Finding finding;
    finding.code = code;
    finding.severity = Severity::Error;
    finding.code_name = code_name(code);
    finding.offset = offset;
    finding.proto_depth = frame.rec.depth;
    finding.proto_path = frame.rec.path;
    finding.pc = pc;
    finding.instruction = ins;
    finding.operand = slot;
    finding.table = table;
    finding.actual = actual;
    finding.limit = limit;
    switch (code) {
      case Code::RegisterOutOfRange:
        finding.message = "operand " + std::string(slot) + " register slot " +
                          std::to_string(actual) + " is outside framesize " +
                          std::to_string(limit);
        break;
      case Code::UpvalueOutOfRange:
        finding.message = "operand " + std::string(slot) + " upvalue index " +
                          std::to_string(actual) + " is outside sizeuv " +
                          std::to_string(limit);
        break;
      case Code::ConstIndexOutOfRange:
        finding.message = "operand " + std::string(slot) + " " + table +
                          " constant index " + std::to_string(actual) +
                          " is outside " + table + " count " +
                          std::to_string(limit);
        break;
      default:
        finding.message = "operand reference out of range";
        break;
    }
    emit_soft(std::move(finding));
  }

  void check_mode_operand(Frame& frame, OpMode mode, uint32_t value,
                          const char* slot, uint32_t pc, uint32_t ins,
                          uint64_t offset) {
    switch (mode) {
      case OpMode::Dst:
      case OpMode::Base:
      case OpMode::Var:
      case OpMode::RBase:
        if (value >= frame.rec.framesize) {
          add_operand_finding(frame, Code::RegisterOutOfRange, "register",
                              slot, pc, ins, offset, value,
                              frame.rec.framesize);
        }
        break;
      case OpMode::Uv:
        if (value >= frame.rec.sizeuv) {
          add_operand_finding(frame, Code::UpvalueOutOfRange, "uv", slot, pc,
                              ins, offset, value, frame.rec.sizeuv);
        }
        break;
      case OpMode::Num:
        if (value >= frame.rec.sizekn) {
          add_operand_finding(frame, Code::ConstIndexOutOfRange, "knum", slot,
                              pc, ins, offset, value, frame.rec.sizekn);
        }
        break;
      case OpMode::Str:
      case OpMode::Tab:
      case OpMode::Func:
      case OpMode::CData:
        if (value >= frame.rec.sizekgc) {
          add_operand_finding(frame, Code::ConstIndexOutOfRange, "kgc", slot,
                              pc, ins, offset, value, frame.rec.sizekgc);
        }
        break;
      case OpMode::Jump:
      case OpMode::FrameSize:
      case OpMode::Lit:
      case OpMode::Lits:
      case OpMode::Pri:
      case OpMode::None:
        break;
    }
  }

  void validate_jump(Frame& frame, uint32_t pc, uint32_t ins, uint32_t d,
                     uint64_t offset) {
    int64_t delta = static_cast<int64_t>(d) -
                    static_cast<int64_t>(detail::kJumpBias);
    int64_t target = static_cast<int64_t>(pc) + 1 + delta;
    uint32_t sizebc = frame.rec.sizebc;
    if (target < 0 || target >= static_cast<int64_t>(sizebc)) {
      Finding finding;
      finding.code = Code::JumpOutOfRange;
      finding.severity = Severity::Error;
      finding.code_name = code_name(Code::JumpOutOfRange);
      finding.message = "jump target pc=" + std::to_string(target) +
                        " from pc=" + std::to_string(pc) + " D=0x" +
                        to_hex(d, 4) + " (delta=" + std::to_string(delta) +
                        ") leaves instruction array [0," +
                        std::to_string(sizebc) + ")";
      finding.offset = offset;
      finding.proto_depth = frame.rec.depth;
      finding.proto_path = frame.rec.path;
      finding.pc = pc;
      finding.instruction = ins;
      finding.operand = "D";
      finding.table = "code";
      finding.actual = static_cast<uint64_t>(target < 0 ? 0 : target);
      finding.limit = sizebc;
      emit_soft(std::move(finding));
      return;
    }
    uint32_t target_pc = static_cast<uint32_t>(target);
    uint32_t target_op = ins_op(frame.insns[target_pc]);
    if (opcode_desc(target_op) == nullptr) {
      Finding finding;
      finding.code = Code::JumpTargetInvalid;
      finding.severity = Severity::Error;
      finding.code_name = code_name(Code::JumpTargetInvalid);
      finding.message = "jump from pc=" + std::to_string(pc) +
                        " lands at pc=" + std::to_string(target_pc) +
                        " whose opcode byte 0x" + to_hex(target_op, 2) +
                        " is not a known LuaJIT 2.x instruction";
      finding.offset = frame.bc_offset + uint64_t(target_pc) * 4;
      finding.proto_depth = frame.rec.depth;
      finding.proto_path = frame.rec.path;
      finding.pc = pc;
      finding.instruction = ins;
      finding.operand = "D";
      finding.table = "code";
      finding.actual = target_op;
      finding.limit = detail::kOpcodeCount;
      emit_soft(std::move(finding));
    }
  }

  void validate_instructions(Frame& frame) {
    for (uint32_t pc = 0; pc < frame.rec.sizebc; ++pc) {
      uint32_t ins = frame.insns[pc];
      uint32_t op = ins_op(ins);
      uint64_t offset = frame.bc_offset + uint64_t(pc) * 4;
      const OpDesc* desc = opcode_desc(op);
      if (desc == nullptr) {
        Finding finding;
        finding.code = Code::BadOpcode;
        finding.severity = Severity::Error;
        finding.code_name = code_name(Code::BadOpcode);
        finding.message = "pc=" + std::to_string(pc) + " carries unknown "
                          "opcode byte 0x" + to_hex(op, 2) + " (valid range "
                          "0.." + std::to_string(detail::kOpcodeCount - 1) +
                          ")";
        finding.offset = offset;
        finding.proto_depth = frame.rec.depth;
        finding.proto_path = frame.rec.path;
        finding.pc = pc;
        finding.instruction = ins;
        finding.table = "opcode";
        finding.actual = op;
        finding.limit = detail::kOpcodeCount;
        emit_soft(std::move(finding));
        continue;
      }

      uint32_t a = ins_a(ins);
      uint32_t b = ins_b(ins);
      uint32_t c = ins_c(ins);
      uint32_t d = ins_d(ins);

      check_mode_operand(frame, desc->a, a, "A", pc, ins, offset);
      if (desc->b != OpMode::None) {
        check_mode_operand(frame, desc->b, b, "B", pc, ins, offset);
      }
      if (desc->c != OpMode::None) {
        if (desc->b == OpMode::None) {
          check_mode_operand(frame, desc->c, d, "D", pc, ins, offset);
        } else {
          check_mode_operand(frame, desc->c, c, "C", pc, ins, offset);
        }
      }
      if (desc->c == OpMode::Jump) {
        validate_jump(frame, pc, ins, d, offset);
      }
    }
  }
};

} // namespace

ScanReport scan(const uint8_t* data, size_t size,
                const ScanOptions& options) {
  ScanReport report;
  if (data == nullptr && size != 0) {
    Finding finding;
    finding.code = Code::BadMagic;
    finding.severity = Severity::Error;
    finding.code_name = code_name(Code::BadMagic);
    finding.message = "null input pointer with non-zero size";
    report.findings.push_back(std::move(finding));
    report.aborted = true;
    return report;
  }
  Scanner scanner(data ? data : reinterpret_cast<const uint8_t*>(""), size,
                  options, report);
  scanner.run();
  return report;
}

ScanReport scan(const std::vector<uint8_t>& bytes,
                const ScanOptions& options) {
  return scan(bytes.empty() ? nullptr : bytes.data(), bytes.size(), options);
}

FileScanResult scan_file(const std::string& path,
                          const ScanOptions& options) {
  FileScanResult result;
  std::ifstream stream(path, std::ios::binary | std::ios::ate);
  if (!stream) {
    result.io_error = "cannot open file: " + path;
    return result;
  }
  std::streamsize length = stream.tellg();
  if (length < 0) {
    result.io_error = "cannot determine file size: " + path;
    return result;
  }
  stream.seekg(0, std::ios::beg);
  std::vector<uint8_t> bytes(static_cast<size_t>(length));
  if (length > 0) {
    stream.read(reinterpret_cast<char*>(bytes.data()), length);
    if (!stream) {
      result.io_error = "failed reading file: " + path;
      return result;
    }
  }
  result.ok = true;
  result.report = scan(bytes, options);
  return result;
}

} // namespace ljbcscan
