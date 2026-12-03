// lua54_chunk_writer.hpp - Deterministic builder for the Lua 5.4 chunk dialect
// validated by lua_chunk_guard. Used by the corpus generator and the unit
// tests so that the shipped test set and the in-memory mutation tests share
// one encoder. This is test/tooling code, not part of the shipped library.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace lua54test {

// Opcode numbering shared with the validator (Lua 5.4, 0..82).
enum Op : std::uint8_t {
    OP_MOVE = 0, OP_LOADI = 1, OP_LOADF = 2, OP_LOADK = 3, OP_LOADKX = 4,
    OP_LOADFALSE = 5, OP_LOADFALSESKIP = 6, OP_LOADTRUE = 7, OP_LOADNIL = 8,
    OP_GETUPVAL = 9, OP_SETUPVAL = 10, OP_GETTABUP = 11, OP_GETTABLE = 12,
    OP_GETI = 13, OP_GETFIELD = 14, OP_SETTABUP = 15, OP_SETTABLE = 16,
    OP_SETI = 17, OP_SETFIELD = 18, OP_NEWTABLE = 19, OP_SELF = 20,
    OP_ADDI = 21, OP_ADDK = 22, OP_SUBK = 23, OP_MULK = 24, OP_MODK = 25,
    OP_POWK = 26, OP_DIVK = 27, OP_IDIVK = 28, OP_BANDK = 29, OP_BORK = 30,
    OP_BXORK = 31, OP_SHLI = 32, OP_SHRI = 33, OP_ADD = 34, OP_SUB = 35,
    OP_MUL = 36, OP_MOD = 37, OP_POW = 38, OP_DIV = 39, OP_IDIV = 40,
    OP_BAND = 41, OP_BOR = 42, OP_BXOR = 43, OP_SHL = 44, OP_SHR = 45,
    OP_MMBIN = 46, OP_MMBINI = 47, OP_MMBINK = 48, OP_UNM = 49,
    OP_BNOT = 50, OP_NOT = 51, OP_LEN = 52, OP_CONCAT = 53, OP_CLOSE = 54,
    OP_TBC = 55, OP_JMP = 56, OP_EQ = 57, OP_LT = 58, OP_LE = 59,
    OP_EQK = 60, OP_EQI = 61, OP_LTI = 62, OP_LEI = 63, OP_GTI = 64,
    OP_GEI = 65, OP_TEST = 66, OP_TESTSET = 67, OP_CALL = 68,
    OP_TAILCALL = 69, OP_RETURN = 70, OP_RETURN0 = 71, OP_RETURN1 = 72,
    OP_FORLOOP = 73, OP_FORPREP = 74, OP_TFORPREP = 75, OP_TFORCALL = 76,
    OP_TFORLOOP = 77, OP_SETLIST = 78, OP_CLOSURE = 79, OP_VARARG = 80,
    OP_VARARGPREP = 81, OP_EXTRAARG = 82,
};

// Classic Lua 5.4 32-bit instruction packing:
//   Op@0..6  A@7..14  C@15..22  B@23..30 ; Bx@15..30 ; Ax@7..30.
inline std::uint32_t encABC(std::uint8_t op, std::uint8_t a,
                           std::uint8_t b = 0, std::uint8_t c = 0) {
    return static_cast<std::uint32_t>(op) |
           (static_cast<std::uint32_t>(a) << 7) |
           (static_cast<std::uint32_t>(c) << 15) |
           (static_cast<std::uint32_t>(b) << 23);
}

inline std::uint32_t encABx(std::uint8_t op, std::uint8_t a,
                            std::uint32_t bx) {
    return static_cast<std::uint32_t>(op) |
           (static_cast<std::uint32_t>(a) << 7) |
           ((bx & 0xFFFFu) << 15);
}

inline std::uint32_t encAx(std::uint8_t op, std::uint32_t ax) {
    return static_cast<std::uint32_t>(op) | ((ax & 0xFFFFFFu) << 7);
}

// sBx is excess-32767; jump target PC == pc + 1 + sBx.
inline std::uint32_t encAsBx(std::uint8_t op, std::uint8_t a, int sbx) {
    return encABx(op, a, static_cast<std::uint32_t>(sbx + 32767));
}

// sJ is excess-8388607; jump target PC == pc + 1 + sJ.
inline std::uint32_t encSJ(std::uint8_t op, int sj) {
    return encAx(op, static_cast<std::uint32_t>(sj + 8388607));
}

class ByteWriter {
public:
    std::vector<std::uint8_t> bytes;

    void u8(std::uint8_t value) { bytes.push_back(value); }

    void u32le(std::uint32_t value) {
        for (int i = 0; i < 4; ++i)
            bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }

    void i32le(std::int32_t value) {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        u32le(bits);
    }

    void u64le(std::uint64_t value) {
        for (int i = 0; i < 8; ++i)
            bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }

    void i64le(std::int64_t value) {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        u64le(bits);
    }

    void f64le(double value) {
        std::uint64_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        u64le(bits);
    }

    // 7-bit big-endian group varint with the 0x80 terminator on the final
    // (least-significant group) byte, matching Lua 5.4 dumpSize.
    void varu(std::uint64_t value) {
        std::uint8_t groups[16];
        int count = 0;
        do {
            groups[count++] = static_cast<std::uint8_t>(value & 0x7Fu);
            value >>= 7;
        } while (value != 0 && count < 16);
        for (int i = count - 1; i >= 0; --i) {
            std::uint8_t byte = groups[i] & 0x7Fu;
            if (i == 0) byte |= 0x80u;  // LSB group is emitted last.
            bytes.push_back(byte);
        }
    }

    void raw(const void* data, std::size_t length) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), p, p + length);
    }

    void rawBytes(const std::vector<std::uint8_t>& data) {
        bytes.insert(bytes.end(), data.begin(), data.end());
    }

    // Varint-length-prefixed raw string.
    void lstring(const std::string& value) {
        varu(value.size());
        raw(value.data(), value.size());
    }

    // Lua convention: dumped strings include the trailing NUL in the length.
    void luaString(const std::string& value) {
        lstring(value + '\0');
    }

    void instruction(std::uint32_t word) { u32le(word); }

    std::vector<std::uint8_t> take() { return std::move(bytes); }
};

struct WConstant {
    std::uint8_t tag = 0x00;
    std::string text;
    std::int64_t intValue = 0;
    double numValue = 0.0;
    bool rawPayload = false;  // For illegal-tag cases: emit tag only.

    static WConstant nil() { return WConstant{0x00, "", 0, 0.0, false}; }
    static WConstant boolean(bool value) {
        return WConstant{static_cast<std::uint8_t>(value ? 0x11 : 0x01), "",
                         0, 0.0, false};
    }
    static WConstant integer(std::int64_t value) {
        return WConstant{0x13, "", value, 0.0, false};
    }
    static WConstant number(double value) {
        return WConstant{0x03, "", 0, value, false};
    }
    static WConstant string(const std::string& value, bool longForm = false) {
        return WConstant{static_cast<std::uint8_t>(longForm ? 0x14 : 0x04),
                         value, 0, 0.0, false};
    }
    static WConstant illegalTag(std::uint8_t tag) {
        return WConstant{tag, "", 0, 0.0, true};
    }
};

struct WUpvalue {
    std::uint8_t instack = 0;
    std::uint8_t idx = 0;
    std::uint8_t kind = 0;
    std::string name = "_ENV";
};

struct WProto {
    std::string source = "@corpus.lua";
    std::int32_t linedefined = 0;
    std::int32_t lastlinedefined = 0;
    std::uint8_t numparams = 0;
    std::uint8_t is_vararg = 1;
    std::uint8_t maxstacksize = 8;
    std::vector<std::uint32_t> code;
    std::vector<WConstant> constants;
    std::vector<WUpvalue> upvalues;
    std::vector<WProto> children;
    std::vector<std::uint8_t> lineinfo;

    void emit(ByteWriter& w) const {
        w.luaString(source);
        w.i32le(linedefined);
        w.i32le(lastlinedefined);
        w.u8(numparams);
        w.u8(is_vararg);
        w.u8(maxstacksize);

        w.varu(code.size());
        for (std::uint32_t word : code) w.instruction(word);

        w.varu(constants.size());
        for (const WConstant& c : constants) {
            w.u8(c.tag);
            if (c.rawPayload) continue;  // Malformed tag with no payload.
            switch (c.tag) {
                case 0x03: w.f64le(c.numValue); break;
                case 0x13: w.i64le(c.intValue); break;
                case 0x04:
                case 0x14: w.luaString(c.text); break;
                default: break;  // VNIL/VFALSE/VTRUE need no payload.
            }
        }

        w.varu(upvalues.size());
        for (const WUpvalue& u : upvalues) {
            w.u8(u.instack);
            w.u8(u.idx);
            w.u8(u.kind);
            w.luaString(u.name);
        }

        w.varu(children.size());
        for (const WProto& child : children) child.emit(w);

        w.varu(lineinfo.size());
        w.rawBytes(lineinfo);

        w.varu(0);  // zero local-variable records.
    }
};

struct WChunk {
    std::uint8_t topUpvalueCount = 1;
    WProto main;

    static void writeHeader(ByteWriter& w) {
        static const std::uint8_t signature[4] = {0x1b, 'L', 'u', 'a'};
        static const std::uint8_t data[6] = {0x19, 0x93, '\r', '\n', 0x1a, '\n'};
        w.raw(signature, sizeof(signature));
        w.u8(0x54);  // Lua 5.4 version
        w.u8(0x00);  // official format
        w.raw(data, sizeof(data));
        w.u8(4);   // sizeof(Instruction)
        w.u8(8);   // sizeof(lua_Integer)
        w.u8(8);   // sizeof(lua_Number)
        w.u64le(0x5678);
        w.f64le(370.5);
    }

    std::vector<std::uint8_t> serialize() const {
        ByteWriter w;
        writeHeader(w);
        w.u8(topUpvalueCount);
        main.emit(w);
        return w.take();
    }
};

// Build a copy of `chunk` with the 8 LUAC_INT header bytes byte-reversed.
inline std::vector<std::uint8_t> tamperLuacIntEndian(
    std::vector<std::uint8_t> bytes) {
    std::reverse(bytes.begin() + 15, bytes.begin() + 23);
    return bytes;
}

// Byte-swap every 4-byte instruction word in the main code array. The caller
// must know the main code starts after the fixed header + top byte + proto
// prologue; this helper swaps words at an explicit offset/count.
inline void byteSwapWords(std::vector<std::uint8_t>& bytes,
                          std::size_t wordOffset, std::size_t wordCount) {
    for (std::size_t i = 0; i < wordCount; ++i) {
        std::size_t p = wordOffset + i * 4;
        std::swap(bytes[p + 0], bytes[p + 3]);
        std::swap(bytes[p + 1], bytes[p + 2]);
    }
}

} // namespace lua54test
