// lua54_inspect.cpp - implementation of the Lua 5.4 chunk policy validator.
// See include/lua_chunk_guard/lua54_inspect.hpp and README.md.

#include "lua_chunk_guard/lua54_inspect.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <utility>

namespace lua_chunk_guard {

namespace {

// ---------------------------------------------------------------------------
// Wire constants (Lua 5.4 binary chunk format)
// ---------------------------------------------------------------------------

constexpr std::uint8_t kSignature[4] = {0x1b, 'L', 'u', 'a'};
constexpr std::uint8_t kVersion = 0x54;        // Lua 5.4
constexpr std::uint8_t kFormat = 0x00;         // official format
constexpr std::uint8_t kLuacData[6] = {0x19, 0x93, '\r', '\n', 0x1a, '\n'};
constexpr std::uint8_t kInstructionSize = 4;
constexpr std::uint8_t kIntegerSize = 8;
constexpr std::uint8_t kNumberSize = 8;

// Offsets inside the fixed 31-byte header.
constexpr std::size_t kHeaderSize = 31;
constexpr std::size_t kOffsetVersion = 4;
constexpr std::size_t kOffsetFormat = 5;
constexpr std::size_t kOffsetData = 6;
constexpr std::size_t kOffsetWidthInstr = 12;
constexpr std::size_t kOffsetWidthInt = 13;
constexpr std::size_t kOffsetWidthNum = 14;
constexpr std::size_t kOffsetLuacInt = 15;  // 8 bytes, LE, value 0x5678
constexpr std::size_t kOffsetLuacNum = 23;  // 8 bytes, LE IEEE-754, 370.5

constexpr std::uint8_t kLuacIntBytes[8] = {0x78, 0x56, 0x00, 0x00,
                                          0x00, 0x00, 0x00, 0x00};
// 370.5 as little-endian IEEE-754 double.
// 370.5 == 1.447265625 * 2^8 -> bit pattern 0x4077280000000000.
constexpr std::uint8_t kLuacNumBytes[8] = {0x00, 0x00, 0x00, 0x00,
                                          0x00, 0x28, 0x77, 0x40};

// Constant variant tags as serialized by Lua 5.4 (lobject.h variant tags).
constexpr std::uint8_t kTagNil = 0x00;
constexpr std::uint8_t kTagFalse = 0x01;
constexpr std::uint8_t kTagTrue = 0x11;
constexpr std::uint8_t kTagNumFlt = 0x03;
constexpr std::uint8_t kTagNumInt = 0x13;
constexpr std::uint8_t kTagShrStr = 0x04;
constexpr std::uint8_t kTagLngStr = 0x14;

bool isStringTag(std::uint8_t tag) {
    return tag == kTagShrStr || tag == kTagLngStr;
}

// ---------------------------------------------------------------------------
// Opcode table - Lua 5.4, 83 opcodes, OP_MOVE == 0 .. OP_EXTRAARG == 82.
// ---------------------------------------------------------------------------

enum Op : std::uint8_t {
    OP_MOVE = 0,
    OP_LOADI = 1,
    OP_LOADF = 2,
    OP_LOADK = 3,
    OP_LOADKX = 4,
    OP_LOADFALSE = 5,
    OP_LOADFALSESKIP = 6,
    OP_LOADTRUE = 7,
    OP_LOADNIL = 8,
    OP_GETUPVAL = 9,
    OP_SETUPVAL = 10,
    OP_GETTABUP = 11,
    OP_GETTABLE = 12,
    OP_GETI = 13,
    OP_GETFIELD = 14,
    OP_SETTABUP = 15,
    OP_SETTABLE = 16,
    OP_SETI = 17,
    OP_SETFIELD = 18,
    OP_NEWTABLE = 19,
    OP_SELF = 20,
    OP_ADDI = 21,
    OP_ADDK = 22,
    OP_SUBK = 23,
    OP_MULK = 24,
    OP_MODK = 25,
    OP_POWK = 26,
    OP_DIVK = 27,
    OP_IDIVK = 28,
    OP_BANDK = 29,
    OP_BORK = 30,
    OP_BXORK = 31,
    OP_SHLI = 32,
    OP_SHRI = 33,
    OP_ADD = 34,
    OP_SUB = 35,
    OP_MUL = 36,
    OP_MOD = 37,
    OP_POW = 38,
    OP_DIV = 39,
    OP_IDIV = 40,
    OP_BAND = 41,
    OP_BOR = 42,
    OP_BXOR = 43,
    OP_SHL = 44,
    OP_SHR = 45,
    OP_MMBIN = 46,
    OP_MMBINI = 47,
    OP_MMBINK = 48,
    OP_UNM = 49,
    OP_BNOT = 50,
    OP_NOT = 51,
    OP_LEN = 52,
    OP_CONCAT = 53,
    OP_CLOSE = 54,
    OP_TBC = 55,
    OP_JMP = 56,
    OP_EQ = 57,
    OP_LT = 58,
    OP_LE = 59,
    OP_EQK = 60,
    OP_EQI = 61,
    OP_LTI = 62,
    OP_LEI = 63,
    OP_GTI = 64,
    OP_GEI = 65,
    OP_TEST = 66,
    OP_TESTSET = 67,
    OP_CALL = 68,
    OP_TAILCALL = 69,
    OP_RETURN = 70,
    OP_RETURN0 = 71,
    OP_RETURN1 = 72,
    OP_FORLOOP = 73,
    OP_FORPREP = 74,
    OP_TFORPREP = 75,
    OP_TFORCALL = 76,
    OP_TFORLOOP = 77,
    OP_SETLIST = 78,
    OP_CLOSURE = 79,
    OP_VARARG = 80,
    OP_VARARGPREP = 81,
    OP_EXTRAARG = 82,
};

constexpr unsigned kOpcodeCount = 83;  // 0..82

// Classic Lua 5.4 32-bit instruction field layout (little-endian words):
//   Op  bits  0.. 6 (7)
//   A   bits  7..14 (8)
//   C   bits 15..22 (8)
//   B   bits 23..30 (8)
//   Bx  bits 15..30 (16)  (C | B)
//   Ax  bits  7..30 (24)  (A | C | B)
//   sBx = Bx - 32767 ; sJ = Ax - 8388607.
inline unsigned opcodeOf(std::uint32_t w) { return w & 0x7Fu; }
inline unsigned argA(std::uint32_t w) { return (w >> 7) & 0xFFu; }
inline unsigned argC(std::uint32_t w) { return (w >> 15) & 0xFFu; }
inline unsigned argB(std::uint32_t w) { return (w >> 23) & 0xFFu; }
inline unsigned argBx(std::uint32_t w) { return (w >> 15) & 0xFFFFu; }
inline unsigned argAx(std::uint32_t w) { return (w >> 7) & 0xFFFFFFu; }

constexpr int kBxBias = 32767;       // MAXARG_sBx = MAXARG_Bx >> 1
constexpr int kJBias = 8388607;      // OFFSET_sJ = MAXARG_sJ >> 1

inline int signedBx(std::uint32_t w) { return static_cast<int>(argBx(w)) - kBxBias; }
inline int signedJ(std::uint32_t w) { return static_cast<int>(argAx(w)) - kJBias; }

bool isReturnTerminator(unsigned op) {
    return op == OP_RETURN || op == OP_RETURN0 || op == OP_RETURN1;
}

// ---------------------------------------------------------------------------
// Varint decoding (Lua 5.4 dumpSize encoding: big-endian 7-bit groups,
// the final group carries the 0x80 terminator bit).
// ---------------------------------------------------------------------------

enum class VarintResult { Ok, Truncated, Overflow, TooLong };

VarintResult decodeVarint(const std::uint8_t* data, std::size_t size,
                         int maxGroups, std::uint64_t& value,
                         std::size_t& consumed) {
    std::uint64_t x = 0;
    for (int group = 0; group < maxGroups; ++group) {
        if (static_cast<std::size_t>(group) >= size) {
            consumed = static_cast<std::size_t>(group);
            return VarintResult::Truncated;
        }
        std::uint8_t byte = data[group];
        std::uint64_t payload = static_cast<std::uint64_t>(byte & 0x7Fu);

        // Explicit overflow guard for (x << 7) | payload.
        const std::uint64_t maxShifted = std::numeric_limits<std::uint64_t>::max() >> 7;
        if (x > maxShifted) {
            consumed = static_cast<std::size_t>(group);
            return VarintResult::Overflow;
        }
        x = (x << 7) | payload;

        if ((byte & 0x80u) != 0) {
            value = x;
            consumed = static_cast<std::size_t>(group) + 1;
            return VarintResult::Ok;
        }

        // A continuation byte at the last allowed group means another group
        // would be required -> the encoding cannot fit the width.
        if (group + 1 >= maxGroups) {
            consumed = static_cast<std::size_t>(group) + 1;
            return VarintResult::TooLong;
        }
    }
    consumed = static_cast<std::size_t>(maxGroups);
    return VarintResult::TooLong;
}

// ---------------------------------------------------------------------------
// Parsed Proto tree
// ---------------------------------------------------------------------------

struct Constant {
    std::uint8_t tag = kTagNil;
    bool isString = false;
    std::string text;
    std::int64_t integer = 0;
    double number = 0.0;
    std::size_t offset = 0;
};

struct UpvalueDesc {
    std::uint8_t instack = 0;
    std::uint8_t idx = 0;
    std::uint8_t kind = 0;
    std::string name;
    std::size_t offset = 0;
};

struct Proto {
    std::size_t startOffset = 0;
    int id = -1;
    int depth = 0;
    std::string source;
    std::int32_t linedefined = 0;
    std::int32_t lastlinedefined = 0;
    std::uint8_t numparams = 0;
    std::uint8_t is_vararg = 0;
    std::uint8_t maxstacksize = 2;
    std::size_t codeOffset = 0;
    std::vector<std::uint32_t> code;
    std::vector<Constant> constants;
    std::vector<UpvalueDesc> upvalues;
    std::vector<std::unique_ptr<Proto>> children;
};

// ---------------------------------------------------------------------------
// Bounds-checked cursor over the input buffer
// ---------------------------------------------------------------------------

class Cursor {
public:
    Cursor(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size), pos_(0) {}

    std::size_t size() const { return size_; }
    std::size_t pos() const { return pos_; }
    std::size_t remaining() const { return size_ - pos_; }
    bool eof() const { return pos_ >= size_; }

    void seek(std::size_t pos) { pos_ = std::min(pos, size_); }

    bool readByte(std::uint8_t& out) {
        if (pos_ >= size_) return false;
        out = data_[pos_++];
        return true;
    }

    bool readRaw(std::size_t count, const std::uint8_t*& out) {
        if (count > size_ - pos_) return false;
        out = data_ + pos_;
        pos_ += count;
        return true;
    }

    bool readLeU32(std::uint32_t& out) {
        const std::uint8_t* p;
        if (!readRaw(4, p)) return false;
        out = static_cast<std::uint32_t>(p[0])
            | (static_cast<std::uint32_t>(p[1]) << 8)
            | (static_cast<std::uint32_t>(p[2]) << 16)
            | (static_cast<std::uint32_t>(p[3]) << 24);
        return true;
    }

    bool readLeI32(std::int32_t& out) {
        std::uint32_t u;
        if (!readLeU32(u)) return false;
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    bool readLeU64(std::uint64_t& out) {
        const std::uint8_t* p;
        if (!readRaw(8, p)) return false;
        std::uint64_t x = 0;
        for (int i = 7; i >= 0; --i) x = (x << 8) | p[i];
        out = x;
        return true;
    }

    bool readLeI64(std::int64_t& out) {
        std::uint64_t u;
        if (!readLeU64(u)) return false;
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    bool readLeF64(double& out) {
        std::uint64_t u;
        if (!readLeU64(u)) return false;
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }

    // Read a varint; returns false and sets `reason` on failure.
    bool readVarint(int maxGroups, std::uint64_t& value, VarintResult& reason,
                    std::size_t& fieldOffset) {
        fieldOffset = pos_;
        std::size_t consumed = 0;
        reason = decodeVarint(data_ + pos_, size_ - pos_, maxGroups, value,
                              consumed);
        if (reason != VarintResult::Ok) return false;
        pos_ += consumed;
        return true;
    }

    // Read a length-prefixed string (varint byte length + raw bytes).
    bool readString(int maxGroups, std::string& out,
                    LuaFindingCode& varCode) {
        std::uint64_t len = 0;
        VarintResult reason;
        std::size_t off;
        if (!readVarint(maxGroups, len, reason, off)) {
            varCode = (reason == VarintResult::Truncated)
                          ? LuaFindingCode::VarintTruncated
                          : (reason == VarintResult::Overflow
                                 ? LuaFindingCode::VarintOverflow
                                 : LuaFindingCode::VarintTooLong);
            return false;
        }
        if (len > size_ - pos_) {
            varCode = LuaFindingCode::TruncatedChunk;
            return false;
        }
        const std::uint8_t* p;
        if (!readRaw(static_cast<std::size_t>(len), p)) {
            varCode = LuaFindingCode::TruncatedChunk;
            return false;
        }
        out.assign(reinterpret_cast<const char*>(p),
                    static_cast<std::size_t>(len));
        return true;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_;
};

// ---------------------------------------------------------------------------
// Inspector
// ---------------------------------------------------------------------------

class Inspector {
public:
    Inspector(const std::uint8_t* data, std::size_t size, LuaChunkPolicy policy)
        : buffer_(data), bufferSize_(size), cur_(data, size),
          policy_(std::move(policy)) {}

    LuaChunkReport run() {
        report_.chunk_bytes = cur_.size();

        validateHeader();
        if (fatalHeader_) {
            finalize();
            return report_;
        }

        std::uint8_t topUpCount = 0;
        if (!cur_.readByte(topUpCount)) {
            add(LuaFindingCode::TruncatedChunk,
                "missing top-level sizeupvalues byte after header",
                kHeaderSize);
            finalize();
            return report_;
        }
        topUpCount_ = topUpCount;

        auto mainProto = std::make_unique<Proto>();
        mainProto->id = nextProtoId_++;
        mainProto->depth = 0;
        if (!parseProto(*mainProto)) {
            finalize();
            return report_;
        }
        mainProto_ = std::move(mainProto);

        if (cur_.pos() != cur_.size()) {
            add(LuaFindingCode::TrailingBytes,
                "chunk has " + std::to_string(cur_.size() - cur_.pos()) +
                    " trailing byte(s) after the main Proto",
                cur_.pos(), mainProto_->id, 0);
        }

        if (static_cast<std::size_t>(topUpCount_) != mainProto_->upvalues.size()) {
            add(LuaFindingCode::TopUpvalueMismatch,
                "top-level sizeupvalues=" + std::to_string(topUpCount_) +
                    " but main Proto declares " +
                    std::to_string(mainProto_->upvalues.size()),
                kHeaderSize, mainProto_->id, 0);
        }

        auditTree(*mainProto_, nullptr);
        finalize();
        return report_;
    }

private:
    // Cursor does not expose the base pointer; keep a reference to the buffer
    // for header compares.
    const std::uint8_t* buffer_ = nullptr;
    std::size_t bufferSize_ = 0;
    Cursor cur_;
    LuaChunkPolicy policy_;
    LuaChunkReport report_;
    int nextProtoId_ = 0;
    int maxDepthSeen_ = 0;
    std::size_t totalProtos_ = 0;
    std::uint8_t topUpCount_ = 0;
    bool fatalHeader_ = false;
    std::unique_ptr<Proto> mainProto_;

    void add(LuaFindingCode code, const std::string& message,
            std::size_t offset = 0, int protoId = -1, int depth = -1,
            int pc = -1) {
        LuaChunkFinding f;
        f.code = code;
        f.code_name = finding_code_name(code);
        f.message = message;
        f.offset = offset;
        f.proto_id = protoId;
        f.depth = depth;
        f.pc = pc;
        report_.findings.push_back(std::move(f));
    }

    void finalize() {
        report_.accepted = report_.findings.empty();
        report_.proto_count = nextProtoId_;
        report_.max_proto_depth = maxDepthSeen_;
        if (mainProto_) {
            accumulateStats(*mainProto_);
        }
    }

    void accumulateStats(const Proto& p) {
        report_.instruction_count += p.code.size();
        report_.constant_count += p.constants.size();
        report_.upvalue_count += p.upvalues.size();
        for (const auto& child : p.children) accumulateStats(*child);
    }

    bool bytesAt(std::size_t off, const std::uint8_t* expected,
                 std::size_t len) const {
        if (off + len > bufferSize_) return false;
        return std::memcmp(buffer_ + off, expected, len) == 0;
    }

    void validateHeader() {
        // Signature.
        if (bufferSize_ < 4 || !bytesAt(0, kSignature, 4)) {
            add(LuaFindingCode::BadSignature,
                "expected Lua signature \\x1bLua at offset 0", 0);
            fatalHeader_ = true;
            return;
        }
        // Version / format / LUAC_DATA.
        if (bufferSize_ <= kOffsetVersion || buffer_[kOffsetVersion] != kVersion) {
            add(LuaFindingCode::BadVersion,
                "version byte must be 0x54 (Lua 5.4)", kOffsetVersion);
            fatalHeader_ = true;
        }
        if (bufferSize_ <= kOffsetFormat || buffer_[kOffsetFormat] != kFormat) {
            add(LuaFindingCode::BadFormat, "format byte must be 0x00",
                kOffsetFormat);
            fatalHeader_ = true;
        }
        if (bufferSize_ < kOffsetData + sizeof(kLuacData) ||
            !bytesAt(kOffsetData, kLuacData, sizeof(kLuacData))) {
            add(LuaFindingCode::BadLuacData,
                "LUAC_DATA \\x19\\x93\\r\\n\\x1a\\n mismatch", kOffsetData);
            fatalHeader_ = true;
        }
        // Width bytes.
        if (bufferSize_ <= kOffsetWidthInstr ||
            buffer_[kOffsetWidthInstr] != kInstructionSize) {
            add(LuaFindingCode::BadInstructionWidth,
                "sizeof(Instruction) width must be 4", kOffsetWidthInstr);
            fatalHeader_ = true;
        }
        if (bufferSize_ <= kOffsetWidthInt ||
            buffer_[kOffsetWidthInt] != kIntegerSize) {
            add(LuaFindingCode::BadIntegerWidth,
                "sizeof(lua_Integer) width must be 8", kOffsetWidthInt);
            fatalHeader_ = true;
        }
        if (bufferSize_ <= kOffsetWidthNum ||
            buffer_[kOffsetWidthNum] != kNumberSize) {
            add(LuaFindingCode::BadNumberWidth,
                "sizeof(lua_Number) width must be 8", kOffsetWidthNum);
            fatalHeader_ = true;
        }
        // Endianness / conversion canaries (raw byte compare detects swaps).
        if (bufferSize_ < kOffsetLuacInt + 8) {
            add(LuaFindingCode::TruncatedChunk,
                "truncated header while reading LUAC_INT", kOffsetLuacInt);
            fatalHeader_ = true;
        } else if (!bytesAt(kOffsetLuacInt, kLuacIntBytes, 8)) {
            add(LuaFindingCode::BadLuacInt,
                "LUAC_INT must be 0x5678 in little-endian; endian tamper or "
                "unsupported integer encoding",
                kOffsetLuacInt);
            fatalHeader_ = true;
        }
        if (bufferSize_ < kOffsetLuacNum + 8) {
            add(LuaFindingCode::TruncatedChunk,
                "truncated header while reading LUAC_NUM", kOffsetLuacNum);
            fatalHeader_ = true;
        } else if (!bytesAt(kOffsetLuacNum, kLuacNumBytes, 8)) {
            add(LuaFindingCode::BadLuacNum,
                "LUAC_NUM must be 370.5 as little-endian IEEE-754; endian "
                "tamper or unsupported number encoding",
                kOffsetLuacNum);
            fatalHeader_ = true;
        }
        // Header checks use direct buffer access; move the cursor to the end
        // of the fixed header so proto parsing starts at offset 31.
        cur_.seek(kHeaderSize);
    }

    bool readCount(std::size_t& count, LuaFindingCode limitCode,
                   std::size_t limit, int protoId, int depth) {
        std::uint64_t value = 0;
        VarintResult reason;
        std::size_t off;
        if (!cur_.readVarint(policy_.max_varint_groups, value, reason, off)) {
            LuaFindingCode code = LuaFindingCode::VarintTruncated;
            if (reason == VarintResult::Overflow) code = LuaFindingCode::VarintOverflow;
            if (reason == VarintResult::TooLong) code = LuaFindingCode::VarintTooLong;
            add(code, "cannot decode count varint", off, protoId, depth);
            return false;
        }
        if (value > limit) {
            add(limitCode,
                "count " + std::to_string(value) + " exceeds policy limit " +
                    std::to_string(limit),
                off, protoId, depth);
            return false;
        }
        count = static_cast<std::size_t>(value);
        return true;
    }

    bool parseString(std::string& out, int protoId, int depth) {
        LuaFindingCode code;
        if (!cur_.readString(policy_.max_varint_groups, out, code)) {
            add(code, "malformed length-prefixed string", cur_.pos(), protoId,
                depth);
            return false;
        }
        return true;
    }

    bool parseProto(Proto& p) {
        p.startOffset = cur_.pos();
        maxDepthSeen_ = std::max(maxDepthSeen_, p.depth);
        ++totalProtos_;
        if (totalProtos_ > policy_.max_protos) {
            add(LuaFindingCode::ProtoCountLimit,
                "Proto count exceeds policy.max_protos=" +
                    std::to_string(policy_.max_protos),
                p.startOffset, p.id, p.depth);
            return false;
        }
        if (p.depth > policy_.max_proto_depth) {
            add(LuaFindingCode::ProtoDepthLimit,
                "Proto nesting depth " + std::to_string(p.depth) +
                    " exceeds policy.max_proto_depth=" +
                    std::to_string(policy_.max_proto_depth),
                p.startOffset, p.id, p.depth);
            return false;
        }

        // Source string (may be empty / absent in stripped chunks).
        if (!parseString(p.source, p.id, p.depth)) return false;

        if (!cur_.readLeI32(p.linedefined) ||
            !cur_.readLeI32(p.lastlinedefined)) {
            add(LuaFindingCode::TruncatedChunk, "truncated Proto line info",
                cur_.pos(), p.id, p.depth);
            return false;
        }
        if (!cur_.readByte(p.numparams) || !cur_.readByte(p.is_vararg) ||
            !cur_.readByte(p.maxstacksize)) {
            add(LuaFindingCode::TruncatedChunk,
                "truncated Proto header bytes (numparams/is_vararg/maxstack)",
                cur_.pos(), p.id, p.depth);
            return false;
        }

        // Code array: varint count + raw little-endian Instruction words.
        std::size_t codeCount = 0;
        if (!readCount(codeCount, LuaFindingCode::InstructionCountLimit,
                       policy_.max_instructions, p.id, p.depth)) {
            return false;
        }
        p.codeOffset = cur_.pos();
        p.code.reserve(std::min(codeCount, policy_.max_instructions));
        for (std::size_t i = 0; i < codeCount; ++i) {
            std::uint32_t word = 0;
            if (!cur_.readLeU32(word)) {
                add(LuaFindingCode::TruncatedChunk,
                    "truncated instruction word at index " +
                        std::to_string(i),
                    cur_.pos(), p.id, p.depth, static_cast<int>(i));
                return false;
            }
            p.code.push_back(word);
        }

        // Constant table.
        std::size_t constCount = 0;
        if (!readCount(constCount, LuaFindingCode::ConstantCountLimit,
                       policy_.max_constants, p.id, p.depth)) {
            return false;
        }
        p.constants.reserve(constCount);
        for (std::size_t i = 0; i < constCount; ++i) {
            Constant c;
            c.offset = cur_.pos();
            std::uint8_t tag = 0;
            if (!cur_.readByte(tag)) {
                add(LuaFindingCode::ConstantTruncated,
                    "truncated constant tag at index " + std::to_string(i),
                    cur_.pos(), p.id, p.depth);
                return false;
            }
            c.tag = tag;
            switch (tag) {
                case kTagNil:
                case kTagFalse:
                case kTagTrue:
                    break;
                case kTagNumFlt:
                    if (!cur_.readLeF64(c.number)) {
                        add(LuaFindingCode::ConstantTruncated,
                            "truncated VNUMFLT payload at constant " +
                                std::to_string(i),
                            c.offset, p.id, p.depth);
                        return false;
                    }
                    break;
                case kTagNumInt:
                    if (!cur_.readLeI64(c.integer)) {
                        add(LuaFindingCode::ConstantTruncated,
                            "truncated VNUMINT payload at constant " +
                                std::to_string(i),
                            c.offset, p.id, p.depth);
                        return false;
                    }
                    break;
                case kTagShrStr:
                case kTagLngStr: {
                    c.isString = true;
                    if (!parseString(c.text, p.id, p.depth)) {
                        add(LuaFindingCode::ConstantTruncated,
                            "truncated string constant at index " +
                                std::to_string(i),
                            c.offset, p.id, p.depth);
                        return false;
                    }
                    break;
                }
                default:
                    add(LuaFindingCode::BadConstantTag,
                        "illegal constant variant tag 0x" +
                            toHex(tag) + " at constant index " +
                            std::to_string(i),
                        c.offset, p.id, p.depth);
                    return false;
            }
            p.constants.push_back(std::move(c));
        }

        // Upvalue descriptors (name carried inline in this dialect).
        std::size_t upCount = 0;
        if (!readCount(upCount, LuaFindingCode::UpvalueCountLimit,
                       policy_.max_upvalues, p.id, p.depth)) {
            return false;
        }
        p.upvalues.reserve(upCount);
        for (std::size_t i = 0; i < upCount; ++i) {
            UpvalueDesc u;
            u.offset = cur_.pos();
            if (!cur_.readByte(u.instack) || !cur_.readByte(u.idx) ||
                !cur_.readByte(u.kind)) {
                add(LuaFindingCode::TruncatedChunk,
                    "truncated Upvalue descriptor at index " +
                        std::to_string(i),
                    u.offset, p.id, p.depth);
                return false;
            }
            if (!parseString(u.name, p.id, p.depth)) return false;
            p.upvalues.push_back(std::move(u));
        }

        // Nested prototypes.
        std::size_t protoCount = 0;
        if (!readCount(protoCount, LuaFindingCode::ProtoCountLimit,
                       policy_.max_protos, p.id, p.depth)) {
            return false;
        }
        p.children.reserve(protoCount);
        for (std::size_t i = 0; i < protoCount; ++i) {
            auto child = std::make_unique<Proto>();
            child->id = nextProtoId_++;
            child->depth = p.depth + 1;
            if (!parseProto(*child)) return false;
            p.children.push_back(std::move(child));
        }

        // Debug section: line info bytes + local variable records. This is
        // consumed so that trailing-byte detection is exact.
        std::size_t lineCount = 0;
        if (!readCount(lineCount, LuaFindingCode::InstructionCountLimit,
                       policy_.max_instructions, p.id, p.depth)) {
            return false;
        }
        if (lineCount > cur_.remaining()) {
            add(LuaFindingCode::TruncatedChunk,
                "truncated line-info array", cur_.pos(), p.id, p.depth);
            return false;
        }
        const std::uint8_t* linePtr;
        if (!cur_.readRaw(lineCount, linePtr)) return false;

        std::size_t locCount = 0;
        if (!readCount(locCount, LuaFindingCode::ConstantCountLimit,
                       policy_.max_constants, p.id, p.depth)) {
            return false;
        }
        for (std::size_t i = 0; i < locCount; ++i) {
            std::string name;
            if (!parseString(name, p.id, p.depth)) return false;
            std::int32_t startPc = 0, endPc = 0;
            if (!cur_.readLeI32(startPc) || !cur_.readLeI32(endPc)) {
                add(LuaFindingCode::TruncatedChunk,
                    "truncated local-variable record at index " +
                        std::to_string(i),
                    cur_.pos(), p.id, p.depth);
                return false;
            }
        }
        return true;
    }

    static std::string toHex(std::uint8_t v) {
        static const char* digits = "0123456789abcdef";
        return std::string(1, digits[v >> 4]) + digits[v & 0x0F];
    }

    // -----------------------------------------------------------------------
    // Semantic audit (rules 2 & 3) over the parsed tree.
    // -----------------------------------------------------------------------

    void auditTree(const Proto& p, const Proto* parent) {
        auditProtoScalars(p, parent);
        auditInstructions(p);
        for (const auto& child : p.children) auditTree(*child, &p);
    }

    void auditProtoScalars(const Proto& p, const Proto* parent) {
        if (p.maxstacksize < 2 || p.maxstacksize > 250) {
            add(LuaFindingCode::BadMaxStackSize,
                "maxstacksize=" + std::to_string(p.maxstacksize) +
                    " outside allowed range [2, 250]",
                p.startOffset, p.id, p.depth);
        }
        if (p.numparams > p.maxstacksize) {
            add(LuaFindingCode::BadNumParams,
                "numparams=" + std::to_string(p.numparams) +
                    " > maxstacksize=" + std::to_string(p.maxstacksize),
                p.startOffset, p.id, p.depth);
        }

        if (parent == nullptr) {
            // Main chunk: at most one "_ENV" upvalue.
            int envCount = 0;
            for (const UpvalueDesc& u : p.upvalues) {
                if (stripTrailingNul(u.name) == "_ENV") ++envCount;
            }
            if (envCount > 1) {
                add(LuaFindingCode::EnvUpvalueCount,
                    "main Proto declares " + std::to_string(envCount) +
                        " '_ENV' upvalues (at most 1 allowed)",
                    p.startOffset, p.id, p.depth);
            }
        } else {
            for (std::size_t i = 0; i < p.upvalues.size(); ++i) {
                const UpvalueDesc& u = p.upvalues[i];
                if (u.instack > 1) {
                    add(LuaFindingCode::BadUpvalueDescriptor,
                        "upvalue[" + std::to_string(i) +
                            "] instack=" + std::to_string(u.instack) +
                            " is not 0 or 1",
                        u.offset, p.id, p.depth);
                    continue;
                }
                if (u.instack == 1) {
                    // Captured from the parent's register frame.
                    if (static_cast<unsigned>(u.idx) >= parent->maxstacksize) {
                        add(LuaFindingCode::UpvalueParentIndex,
                            "child upvalue[" + std::to_string(i) +
                                "] instack=1 idx=" + std::to_string(u.idx) +
                                " >= parent maxstacksize=" +
                                std::to_string(parent->maxstacksize),
                            u.offset, p.id, p.depth);
                    }
                } else {
                    // Captured from the parent's own upvalue list.
                    if (static_cast<std::size_t>(u.idx) >=
                        parent->upvalues.size()) {
                        add(LuaFindingCode::UpvalueParentIndex,
                            "child upvalue[" + std::to_string(i) +
                                "] instack=0 idx=" + std::to_string(u.idx) +
                                " >= parent upvalue count=" +
                                std::to_string(parent->upvalues.size()),
                            u.offset, p.id, p.depth);
                    }
                }
            }
        }
    }

    static std::string stripTrailingNul(std::string s) {
        while (!s.empty() && s.back() == '\0') s.pop_back();
        return s;
    }

    void auditInstructions(const Proto& p) {
        const std::size_t n = p.code.size();
        if (n == 0) {
            add(LuaFindingCode::EmptyCode, "Proto has an empty code array",
                p.codeOffset, p.id, p.depth);
            return;
        }

        const unsigned ms = p.maxstacksize;
        const std::size_t nk = p.constants.size();
        const std::size_t nu = p.upvalues.size();
        const std::size_t np = p.children.size();

        auto offFor = [&](std::size_t pc) {
            return p.codeOffset + pc * 4;
        };
        auto reg = [&](unsigned r, std::size_t pc, const char* what) {
            if (r >= ms) {
                add(LuaFindingCode::RegisterOutOfRange,
                    std::string(what) + " register R" + std::to_string(r) +
                        " >= maxstacksize " + std::to_string(ms),
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }
        };
        auto constIdx = [&](unsigned idx, std::size_t pc, const char* what) {
            if (static_cast<std::size_t>(idx) >= nk) {
                add(LuaFindingCode::ConstantIndexOutOfRange,
                    std::string(what) + " constant index " +
                        std::to_string(idx) + " >= constants.size() " +
                        std::to_string(nk),
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }
        };
        auto stringKey = [&](unsigned idx, std::size_t pc) {
            if (static_cast<std::size_t>(idx) >= nk) {
                constIdx(idx, pc, "field key");
                return;
            }
            if (!isStringTag(p.constants[idx].tag)) {
                add(LuaFindingCode::FieldKeyNotString,
                    "field/key constant index " + std::to_string(idx) +
                        " has tag 0x" + toHex(p.constants[idx].tag) +
                        " (expected VSHRSTR/VLNGSTR)",
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }
        };
        auto upIdx = [&](unsigned idx, std::size_t pc) {
            if (static_cast<std::size_t>(idx) >= nu) {
                add(LuaFindingCode::UpvalueIndexOutOfRange,
                    "upvalue index " + std::to_string(idx) +
                        " >= upvalues.size() " + std::to_string(nu),
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }
        };
        auto protoIdx = [&](unsigned idx, std::size_t pc) {
            if (static_cast<std::size_t>(idx) >= np) {
                add(LuaFindingCode::ClosureProtoOutOfRange,
                    "OP_CLOSURE proto index " + std::to_string(idx) +
                        " >= Proto.children.size() " + std::to_string(np),
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }
        };
        // Classic RK field: high bit marks a constant, low 7 bits index it.
        auto rk = [&](unsigned x, std::size_t pc, const char* what) {
            if (x & 0x80u) {
                constIdx(x & 0x7Fu, pc, what);
            } else {
                reg(x, pc, what);
            }
        };
        auto jumpTarget = [&](int offset, bool wide, std::size_t pc, Op op) {
            long long target = static_cast<long long>(pc) + 1 + offset;
            if (target < 0 || target >= static_cast<long long>(n)) {
                add(LuaFindingCode::JumpTargetOutOfRange,
                    std::string(opName(op)) + " at pc=" +
                        std::to_string(pc) + " offset=" +
                        std::to_string(offset) + " targets PC " +
                        std::to_string(target) + " outside [0," +
                        std::to_string(n) + ")",
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }
            (void)wide;
        };

        for (std::size_t pc = 0; pc < n; ++pc) {
            const std::uint32_t w = p.code[pc];
            const unsigned op = opcodeOf(w);
            const unsigned a = argA(w);
            const unsigned b = argB(w);
            const unsigned c = argC(w);
            const unsigned bx = argBx(w);

            if (op >= kOpcodeCount) {
                add(LuaFindingCode::UndefinedOpcode,
                    "undefined OpCode " + std::to_string(op) +
                        " (valid range 0..82)",
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
                continue;
            }

            // OP_EXTRAARG is a continuation word owned by LOADKX or by
            // SETLIST with C == 0 (large block number).
            if (op == OP_EXTRAARG) {
                bool owned = false;
                if (pc > 0) {
                    const unsigned prevOp = opcodeOf(p.code[pc - 1]);
                    if (prevOp == OP_LOADKX) {
                        owned = true;
                        const unsigned ax = argAx(w);
                        if (static_cast<std::size_t>(ax) >= nk) {
                            add(LuaFindingCode::ExtraArgConstantOutOfRange,
                                "LOADKX extra argument constant index " +
                                    std::to_string(ax) +
                                    " >= constants.size() " +
                                    std::to_string(nk),
                                offFor(pc), p.id, p.depth,
                                static_cast<int>(pc));
                        }
                    } else if (prevOp == OP_SETLIST &&
                               argC(p.code[pc - 1]) == 0) {
                        owned = true;  // Ax carries the SETLIST block number.
                    }
                }
                if (!owned) {
                    add(LuaFindingCode::LoneExtraArg,
                        "isolated OP_EXTRAARG at pc=" + std::to_string(pc) +
                            " (must immediately follow OP_LOADKX or "
                            "OP_SETLIST with C=0)",
                        offFor(pc), p.id, p.depth, static_cast<int>(pc));
                }
                continue;
            }

            if (op == OP_LOADKX &&
                (pc + 1 >= n || opcodeOf(p.code[pc + 1]) != OP_EXTRAARG)) {
                add(LuaFindingCode::MissingExtraArg,
                    "OP_LOADKX at pc=" + std::to_string(pc) +
                        " is not followed by OP_EXTRAARG",
                    offFor(pc), p.id, p.depth, static_cast<int>(pc));
            }

            switch (op) {
                case OP_MOVE:
                    reg(a, pc, "MOVE destination A");
                    reg(b, pc, "MOVE source B");
                    break;

                case OP_LOADI:
                case OP_LOADF:
                    reg(a, pc, "LOAD destination A");
                    break;

                case OP_LOADK:
                    reg(a, pc, "LOADK destination A");
                    constIdx(bx, pc, "LOADK Bx");
                    break;

                case OP_LOADKX:
                    reg(a, pc, "LOADKX destination A");
                    break;

                case OP_LOADFALSE:
                case OP_LOADFALSESKIP:
                case OP_LOADTRUE:
                    reg(a, pc, "LOAD boolean destination A");
                    break;

                case OP_LOADNIL:
                    reg(a, pc, "LOADNIL destination A");
                    // R[A] .. R[A+B] are cleared.
                    if (static_cast<std::uint64_t>(a) + b >= ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "LOADNIL range R[" + std::to_string(a) +
                                "..R[" + std::to_string(a + b) +
                                "] exceeds maxstacksize " +
                                std::to_string(ms),
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;

                case OP_GETUPVAL:
                    reg(a, pc, "GETUPVAL destination A");
                    upIdx(b, pc);
                    break;

                case OP_SETUPVAL:
                    upIdx(a, pc);
                    reg(b, pc, "SETUPVAL source B");
                    break;

                case OP_GETTABUP:
                    reg(a, pc, "GETTABUP destination A");
                    upIdx(b, pc);
                    stringKey(c, pc);
                    break;

                case OP_GETTABLE:
                    reg(a, pc, "GETTABLE destination A");
                    reg(b, pc, "GETTABLE table B");
                    rk(c, pc, "GETTABLE key C");
                    break;

                case OP_GETI:
                    reg(a, pc, "GETI destination A");
                    reg(b, pc, "GETI table B");
                    break;

                case OP_GETFIELD:
                    reg(a, pc, "GETFIELD destination A");
                    reg(b, pc, "GETFIELD table B");
                    stringKey(c, pc);
                    break;

                case OP_SETTABUP:
                    upIdx(a, pc);
                    stringKey(b, pc);
                    rk(c, pc, "SETTABUP value C");
                    break;

                case OP_SETTABLE:
                    reg(a, pc, "SETTABLE table A");
                    rk(b, pc, "SETTABLE key B");
                    rk(c, pc, "SETTABLE value C");
                    break;

                case OP_SETI:
                    reg(a, pc, "SETI table A");
                    // B is the integer key immediate; C is the RK value.
                    rk(c, pc, "SETI value C");
                    break;
                case OP_SETFIELD:
                    reg(a, pc, "SETFIELD table A");
                    stringKey(b, pc);
                    rk(c, pc, "SETFIELD value C");
                    break;

                case OP_NEWTABLE:
                    reg(a, pc, "NEWTABLE destination A");
                    break;

                case OP_SELF:
                    reg(a, pc, "SELF destination A");
                    reg(b, pc, "SELF table B");
                    rk(c, pc, "SELF key C");
                    // R[A+1] receives the table.
                    if (static_cast<unsigned>(a) + 1 >= ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "SELF writes R[A+1]=R[" + std::to_string(a + 1) +
                                "] >= maxstacksize " + std::to_string(ms),
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;

                case OP_ADDI:
                case OP_SHLI:
                case OP_SHRI:
                    reg(a, pc, "immediate op destination A");
                    reg(b, pc, "immediate op source B");
                    break;

                case OP_ADDK:
                case OP_SUBK:
                case OP_MULK:
                case OP_MODK:
                case OP_POWK:
                case OP_DIVK:
                case OP_IDIVK:
                case OP_BANDK:
                case OP_BORK:
                case OP_BXORK:
                    reg(a, pc, "K-op destination A");
                    reg(b, pc, "K-op source B");
                    constIdx(c, pc, "K-op constant C");
                    break;

                case OP_ADD:
                case OP_SUB:
                case OP_MUL:
                case OP_MOD:
                case OP_POW:
                case OP_DIV:
                case OP_IDIV:
                case OP_BAND:
                case OP_BOR:
                case OP_BXOR:
                case OP_SHL:
                case OP_SHR:
                    reg(a, pc, "arithmetic destination A");
                    rk(b, pc, "arithmetic left B");
                    rk(c, pc, "arithmetic right C");
                    break;

                case OP_MMBIN:
                    reg(a, pc, "MMBIN cache A");
                    reg(b, pc, "MMBIN operand B");
                    rk(c, pc, "MMBIN operand C");
                    break;
                case OP_MMBINI:
                    reg(a, pc, "MMBINI cache A");
                    reg(b, pc, "MMBINI operand B");
                    break;
                case OP_MMBINK:
                    reg(a, pc, "MMBINK cache A");
                    reg(b, pc, "MMBINK operand B");
                    constIdx(c, pc, "MMBINK constant C");
                    break;

                case OP_UNM:
                case OP_BNOT:
                case OP_NOT:
                case OP_LEN:
                    reg(a, pc, "unary op destination A");
                    reg(b, pc, "unary op source B");
                    break;

                case OP_CONCAT:
                    reg(a, pc, "CONCAT destination A");
                    reg(b, pc, "CONCAT first B");
                    reg(c, pc, "CONCAT last C");
                    break;

                case OP_CLOSE:
                case OP_TBC:
                    reg(a, pc, "close/TBC register A");
                    break;

                case OP_JMP:
                    jumpTarget(signedJ(w), true, pc, static_cast<Op>(op));
                    break;

                case OP_EQ:
                case OP_LT:
                case OP_LE:
                    // A is the boolean polarity flag, not a register.
                    rk(b, pc, "comparison left B");
                    rk(c, pc, "comparison right C");
                    break;

                case OP_EQK:
                    reg(a, pc, "EQK register A");
                    constIdx(bx, pc, "EQK constant Bx");
                    break;

                case OP_EQI:
                case OP_LTI:
                case OP_LEI:
                case OP_GTI:
                case OP_GEI:
                    reg(a, pc, "immediate comparison register A");
                    break;

                case OP_TEST:
                    reg(a, pc, "TEST register A");
                    break;

                case OP_TESTSET:
                    reg(a, pc, "TESTSET destination A");
                    reg(b, pc, "TESTSET source B");
                    break;

                case OP_CALL:
                case OP_TAILCALL: {
                    reg(a, pc, "CALL function A");
                    // B = argument count + 1; R[A+1..A+B-1] are args.
                    if (b != 0 &&
                        static_cast<std::uint64_t>(a) + b > ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "CALL argument range R[A+1..A+B-1] exceeds "
                            "maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    if (op == OP_CALL && c != 0 && c != 1 &&
                        static_cast<std::uint64_t>(a) + c > ms + 1) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "CALL result range exceeds maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;
                }

                case OP_RETURN:
                    reg(a, pc, "RETURN first register A");
                    // B = return count + 1; values occupy R[A..A+B-2].
                    if (b >= 2 &&
                        static_cast<std::uint64_t>(a) + b - 1 > ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "RETURN value range R[A..A+B-2] exceeds "
                            "maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;

                case OP_RETURN0:
                    break;

                case OP_RETURN1:
                    reg(a, pc, "RETURN1 register A");
                    break;

                case OP_FORLOOP:
                case OP_FORPREP:
                    reg(a, pc, "for-loop control base A");
                    if (static_cast<unsigned>(a) + 2 >= ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "numeric for control registers R[A..A+2] exceed "
                            "maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    jumpTarget(signedBx(w), false, pc,
                               static_cast<Op>(op));
                    break;

                case OP_TFORPREP:
                    reg(a, pc, "TFORPREP base A");
                    break;

                case OP_TFORCALL:
                    reg(a, pc, "TFORCALL base A");
                    // Classic layout: R[A+3 .. A+2+C] are call results.
                    if (static_cast<std::uint64_t>(a) + 2 + c >= ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "TFORCALL result range R[A+3..A+2+C] exceeds "
                            "maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;

                case OP_TFORLOOP:
                    reg(a, pc, "TFORLOOP base A");
                    jumpTarget(signedBx(w), false, pc,
                               static_cast<Op>(op));
                    break;

                case OP_SETLIST:
                    reg(a, pc, "SETLIST table A");
                    // B registers R[A+1..A+B] are stored.
                    if (b != 0 &&
                        static_cast<std::uint64_t>(a) + b >= ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "SETLIST source range R[A+1..A+B] exceeds "
                            "maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;

                case OP_CLOSURE:
                    reg(a, pc, "CLOSURE destination A");
                    protoIdx(bx, pc);
                    break;

                case OP_VARARG:
                    reg(a, pc, "VARARG destination A");
                    // B = count + 1; copies B-1 values into R[A..A+B-2].
                    if (b >= 2 &&
                        static_cast<std::uint64_t>(a) + b - 2 >= ms) {
                        add(LuaFindingCode::RegisterOutOfRange,
                            "VARARG range R[A..A+B-2] exceeds maxstacksize",
                            offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    }
                    break;

                case OP_VARARGPREP:
                    reg(a, pc, "VARARGPREP register A");
                    break;

                case OP_EXTRAARG:
                    // Handled above.
                    break;

                default:
                    add(LuaFindingCode::UndefinedOpcode,
                        "unhandled OpCode " + std::to_string(op),
                        offFor(pc), p.id, p.depth, static_cast<int>(pc));
                    break;
            }
        }

        if (policy_.require_return_terminator &&
            !isReturnTerminator(opcodeOf(p.code.back()))) {
            add(LuaFindingCode::MissingReturnTerminator,
                "last instruction at pc=" + std::to_string(n - 1) +
                    " is " + opName(static_cast<Op>(opcodeOf(p.code.back()))) +
                    "; Proto must end with OP_RETURN/RETURN0/RETURN1",
                offFor(n - 1), p.id, p.depth, static_cast<int>(n - 1));
        }
    }

    static const char* opName(Op op) {
        switch (op) {
            case OP_MOVE: return "MOVE";
            case OP_LOADI: return "LOADI";
            case OP_LOADF: return "LOADF";
            case OP_LOADK: return "LOADK";
            case OP_LOADKX: return "LOADKX";
            case OP_LOADFALSE: return "LOADFALSE";
            case OP_LOADFALSESKIP: return "LOADFALSESKIP";
            case OP_LOADTRUE: return "LOADTRUE";
            case OP_LOADNIL: return "LOADNIL";
            case OP_GETUPVAL: return "GETUPVAL";
            case OP_SETUPVAL: return "SETUPVAL";
            case OP_GETTABUP: return "GETTABUP";
            case OP_GETTABLE: return "GETTABLE";
            case OP_GETI: return "GETI";
            case OP_GETFIELD: return "GETFIELD";
            case OP_SETTABUP: return "SETTABUP";
            case OP_SETTABLE: return "SETTABLE";
            case OP_SETI: return "SETI";
            case OP_SETFIELD: return "SETFIELD";
            case OP_NEWTABLE: return "NEWTABLE";
            case OP_SELF: return "SELF";
            case OP_ADDI: return "ADDI";
            case OP_ADDK: return "ADDK";
            case OP_SUBK: return "SUBK";
            case OP_MULK: return "MULK";
            case OP_MODK: return "MODK";
            case OP_POWK: return "POWK";
            case OP_DIVK: return "DIVK";
            case OP_IDIVK: return "IDIVK";
            case OP_BANDK: return "BANDK";
            case OP_BORK: return "BORK";
            case OP_BXORK: return "BXORK";
            case OP_SHLI: return "SHLI";
            case OP_SHRI: return "SHRI";
            case OP_ADD: return "ADD";
            case OP_SUB: return "SUB";
            case OP_MUL: return "MUL";
            case OP_MOD: return "MOD";
            case OP_POW: return "POW";
            case OP_DIV: return "DIV";
            case OP_IDIV: return "IDIV";
            case OP_BAND: return "BAND";
            case OP_BOR: return "BOR";
            case OP_BXOR: return "BXOR";
            case OP_SHL: return "SHL";
            case OP_SHR: return "SHR";
            case OP_MMBIN: return "MMBIN";
            case OP_MMBINI: return "MMBINI";
            case OP_MMBINK: return "MMBINK";
            case OP_UNM: return "UNM";
            case OP_BNOT: return "BNOT";
            case OP_NOT: return "NOT";
            case OP_LEN: return "LEN";
            case OP_CONCAT: return "CONCAT";
            case OP_CLOSE: return "CLOSE";
            case OP_TBC: return "TBC";
            case OP_JMP: return "JMP";
            case OP_EQ: return "EQ";
            case OP_LT: return "LT";
            case OP_LE: return "LE";
            case OP_EQK: return "EQK";
            case OP_EQI: return "EQI";
            case OP_LTI: return "LTI";
            case OP_LEI: return "LEI";
            case OP_GTI: return "GTI";
            case OP_GEI: return "GEI";
            case OP_TEST: return "TEST";
            case OP_TESTSET: return "TESTSET";
            case OP_CALL: return "CALL";
            case OP_TAILCALL: return "TAILCALL";
            case OP_RETURN: return "RETURN";
            case OP_RETURN0: return "RETURN0";
            case OP_RETURN1: return "RETURN1";
            case OP_FORLOOP: return "FORLOOP";
            case OP_FORPREP: return "FORPREP";
            case OP_TFORPREP: return "TFORPREP";
            case OP_TFORCALL: return "TFORCALL";
            case OP_TFORLOOP: return "TFORLOOP";
            case OP_SETLIST: return "SETLIST";
            case OP_CLOSURE: return "CLOSURE";
            case OP_VARARG: return "VARARG";
            case OP_VARARGPREP: return "VARARGPREP";
            case OP_EXTRAARG: return "EXTRAARG";
        }
        return "UNKNOWN";
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

const char* finding_code_name(LuaFindingCode code) {
    switch (code) {
        case LuaFindingCode::None: return "None";
        case LuaFindingCode::TruncatedChunk: return "TruncatedChunk";
        case LuaFindingCode::BadSignature: return "BadSignature";
        case LuaFindingCode::BadVersion: return "BadVersion";
        case LuaFindingCode::BadFormat: return "BadFormat";
        case LuaFindingCode::BadLuacData: return "BadLuacData";
        case LuaFindingCode::BadInstructionWidth: return "BadInstructionWidth";
        case LuaFindingCode::BadIntegerWidth: return "BadIntegerWidth";
        case LuaFindingCode::BadNumberWidth: return "BadNumberWidth";
        case LuaFindingCode::BadLuacInt: return "BadLuacInt";
        case LuaFindingCode::BadLuacNum: return "BadLuacNum";
        case LuaFindingCode::VarintTruncated: return "VarintTruncated";
        case LuaFindingCode::VarintOverflow: return "VarintOverflow";
        case LuaFindingCode::VarintTooLong: return "VarintTooLong";
        case LuaFindingCode::TrailingBytes: return "TrailingBytes";
        case LuaFindingCode::TopUpvalueMismatch: return "TopUpvalueMismatch";
        case LuaFindingCode::ProtoDepthLimit: return "ProtoDepthLimit";
        case LuaFindingCode::ProtoCountLimit: return "ProtoCountLimit";
        case LuaFindingCode::InstructionCountLimit: return "InstructionCountLimit";
        case LuaFindingCode::ConstantCountLimit: return "ConstantCountLimit";
        case LuaFindingCode::UpvalueCountLimit: return "UpvalueCountLimit";
        case LuaFindingCode::BadMaxStackSize: return "BadMaxStackSize";
        case LuaFindingCode::BadNumParams: return "BadNumParams";
        case LuaFindingCode::EmptyCode: return "EmptyCode";
        case LuaFindingCode::BadConstantTag: return "BadConstantTag";
        case LuaFindingCode::ConstantTruncated: return "ConstantTruncated";
        case LuaFindingCode::BadUpvalueDescriptor: return "BadUpvalueDescriptor";
        case LuaFindingCode::UpvalueParentIndex: return "UpvalueParentIndex";
        case LuaFindingCode::EnvUpvalueCount: return "EnvUpvalueCount";
        case LuaFindingCode::UndefinedOpcode: return "UndefinedOpcode";
        case LuaFindingCode::LoneExtraArg: return "LoneExtraArg";
        case LuaFindingCode::MissingExtraArg: return "MissingExtraArg";
        case LuaFindingCode::ExtraArgConstantOutOfRange:
            return "ExtraArgConstantOutOfRange";
        case LuaFindingCode::RegisterOutOfRange: return "RegisterOutOfRange";
        case LuaFindingCode::ConstantIndexOutOfRange:
            return "ConstantIndexOutOfRange";
        case LuaFindingCode::FieldKeyNotString: return "FieldKeyNotString";
        case LuaFindingCode::UpvalueIndexOutOfRange:
            return "UpvalueIndexOutOfRange";
        case LuaFindingCode::ClosureProtoOutOfRange:
            return "ClosureProtoOutOfRange";
        case LuaFindingCode::JumpTargetOutOfRange:
            return "JumpTargetOutOfRange";
        case LuaFindingCode::MissingReturnTerminator:
            return "MissingReturnTerminator";
        case LuaFindingCode::FileReadError: return "FileReadError";
        case LuaFindingCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

bool LuaChunkReport::has_code(LuaFindingCode code) const {
    for (const LuaChunkFinding& f : findings) {
        if (f.code == code) return true;
    }
    return false;
}

std::size_t decode_lua54_varint(const std::uint8_t* data, std::size_t size,
                               std::uint64_t& value) {
    if (data == nullptr) return 0;
    std::size_t consumed = 0;
    VarintResult result =
        decodeVarint(data, size, 10, value, consumed);
    return result == VarintResult::Ok ? consumed : 0;
}

LuaChunkReport inspect_lua54_chunk(const std::uint8_t* data, std::size_t size,
                                   const LuaChunkPolicy& policy) {
    LuaChunkReport empty;
    if (data == nullptr || size == 0) {
        LuaChunkFinding f;
        f.code = LuaFindingCode::TruncatedChunk;
        f.code_name = finding_code_name(f.code);
        f.message = "empty or null chunk buffer";
        empty.findings.push_back(std::move(f));
        empty.accepted = false;
        return empty;
    }
    try {
        Inspector inspector(data, size, policy);
        return inspector.run();
    } catch (const std::exception& ex) {
        LuaChunkReport report;
        LuaChunkFinding f;
        f.code = LuaFindingCode::InternalError;
        f.code_name = finding_code_name(f.code);
        f.message = std::string("internal validator error: ") + ex.what();
        report.findings.push_back(std::move(f));
        report.accepted = false;
        return report;
    }
}

LuaChunkReport inspect_lua54_chunk(const std::vector<std::uint8_t>& chunk,
                                   const LuaChunkPolicy& policy) {
    return inspect_lua54_chunk(chunk.data(), chunk.size(), policy);
}

LuaChunkReport inspect_lua54_file(const std::string& path,
                                   const LuaChunkPolicy& policy) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        LuaChunkReport report;
        LuaChunkFinding f;
        f.code = LuaFindingCode::FileReadError;
        f.code_name = finding_code_name(f.code);
        f.message = "cannot open chunk file: " + path;
        f.offset = 0;
        report.findings.push_back(std::move(f));
        report.accepted = false;
        return report;
    }
    const std::streamoff length = file.tellg();
    if (length < 0) {
        LuaChunkReport report;
        LuaChunkFinding f;
        f.code = LuaFindingCode::FileReadError;
        f.code_name = finding_code_name(f.code);
        f.message = "cannot determine chunk file size: " + path;
        report.findings.push_back(std::move(f));
        report.accepted = false;
        return report;
    }
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    file.seekg(0, std::ios::beg);
    if (length > 0 &&
        !file.read(reinterpret_cast<char*>(buffer.data()), length)) {
        LuaChunkReport report;
        LuaChunkFinding f;
        f.code = LuaFindingCode::FileReadError;
        f.code_name = finding_code_name(f.code);
        f.message = "failed reading chunk file: " + path;
        report.findings.push_back(std::move(f));
        report.accepted = false;
        return report;
    }
    return inspect_lua54_chunk(buffer, policy);
}

} // namespace lua_chunk_guard
