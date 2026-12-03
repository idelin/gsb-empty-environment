// lua54_corpus_scenarios.hpp - The deterministic test corpus: valid chunks
// plus targeted tamper/attack chunks. Shared by the corpus generator (which
// writes tests/corpus/*.luac + manifest.tsv) and the C++ test runner (which
// asserts on the same bytes in memory).

#pragma once

#include "lua54_chunk_writer.hpp"

#include <string>
#include <vector>

namespace lua54test {

struct CorpusCase {
    std::string file;
    bool expectAccepted;
    std::vector<std::string> codes;  // Expected finding code names (any hit).
    std::string description;
    std::vector<std::uint8_t> bytes;
};

inline WUpvalue envUp() { return WUpvalue{0, 0, 0, "_ENV"}; }

inline WProto minimalProto(std::uint8_t maxstack = 2) {
    WProto p;
    p.maxstacksize = maxstack;
    p.upvalues = {envUp()};
    p.code = {encABC(OP_RETURN0, 0)};
    return p;
}

// Build a chain of `levels` nested Protos (the returned Proto is the outer).
inline WProto buildDeepChain(int levels) {
    WProto leaf;
    leaf.maxstacksize = 2;
    leaf.code = {encABC(OP_RETURN0, 0)};
    WProto chain = std::move(leaf);
    for (int i = 1; i < levels; ++i) {
        WProto parent;
        parent.maxstacksize = 2;
        parent.code = {encABC(OP_RETURN0, 0)};
        parent.children.push_back(std::move(chain));
        chain = std::move(parent);
    }
    return chain;
}

inline std::vector<CorpusCase> buildCorpusCases() {
    std::vector<CorpusCase> cases;

    auto add = [&](std::string file, bool ok, std::vector<std::string> codes,
                   std::string desc, std::vector<std::uint8_t> bytes) {
        cases.push_back(CorpusCase{std::move(file), ok, std::move(codes),
                                   std::move(desc), std::move(bytes)});
    };

    // -----------------------------------------------------------------------
    // Valid chunks
    // -----------------------------------------------------------------------
    {
        WChunk c;
        c.main = minimalProto(2);
        add("valid_minimal.luac", true, {}, "smallest valid main chunk",
            c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 3;
        m.upvalues = {envUp()};
        m.constants = {WConstant::string("print"), WConstant::string("hi")};
        m.code = {
            encABC(OP_GETTABUP, 0, 0, 0),        // R0 := Up0[K0="print"]
            encABx(OP_LOADK, 1, 1),              // R1 := K1="hi"
            encABC(OP_CALL, 0, 2, 1),            // print("hi")
            encABC(OP_RETURN1, 0),               // return R0
        };
        add("valid_hello.luac", true, {}, "GETTABUP/LOADK/CALL/RETURN1",
            c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 4;
        m.upvalues = {envUp()};
        m.constants = {WConstant::integer(3)};
        m.code = {
            encAsBx(OP_LOADI, 0, 10),            // R0 := 10
            encABC(OP_ADDK, 1, 0, 0),            // R1 := R0 + K0(3)
            encABC(OP_ADD, 2, 1, 0),             // R2 := R1 + R0
            encABC(OP_RETURN1, 2),
        };
        add("valid_arithmetic.luac", true, {},
            "LOADI/ADDK/ADD with RK register operands", c.serialize());
    }
    {
        WChunk c;
        WProto child;
        child.maxstacksize = 2;
        child.code = {encABC(OP_RETURN0, 0)};
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.children.push_back(std::move(child));
        m.code = {
            encABx(OP_CLOSURE, 0, 0),            // R0 := closure(proto 0)
            encABC(OP_RETURN1, 0),
        };
        add("valid_closure_tree.luac", true, {},
            "OP_CLOSURE references child Proto", c.serialize());
    }
    {
        // Main -> child C (captures main R0) -> grandchild G (captures C up0).
        WChunk c;
        WProto grand;
        grand.maxstacksize = 2;
        grand.code = {encABC(OP_RETURN0, 0)};

        WProto child;
        child.maxstacksize = 3;
        child.upvalues = {WUpvalue{1, 0, 0, "x"}};  // instack=1, idx=0 < main ms
        child.children.push_back(std::move(grand));
        child.code = {
            encABx(OP_CLOSURE, 1, 0),            // R1 := closure(grand)
            encABC(OP_GETUPVAL, 0, 0, 0),        // R0 := Up0
            encABC(OP_RETURN1, 0),
        };

        WProto& m = c.main;
        m.maxstacksize = 5;
        m.upvalues = {envUp()};
        m.children.push_back(std::move(child));
        m.code = {
            encABx(OP_CLOSURE, 0, 0),
            encABC(OP_RETURN0, 0),
        };
        add("valid_nested_upvalues.luac", true, {},
            "legitimate instack=1/0 upvalue topology across two levels",
            c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 4;
        m.upvalues = {envUp()};
        m.code = {
            encAsBx(OP_FORPREP, 0, 1),           // pc0 -> pc2 FORLOOP
            encABC(OP_ADDI, 1, 1, 1),            // pc1 body
            encAsBx(OP_FORLOOP, 0, -2),          // pc2 -> pc1 body
            encABC(OP_RETURN0, 0),               // pc3
        };
        add("valid_numeric_for.luac", true, {},
            "FORPREP/FORLOOP negative offsets stay in range", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 8;
        m.upvalues = {envUp()};
        m.code = {
            encABC(OP_TFORPREP, 0, 0, 0),
            encABC(OP_TFORCALL, 0, 0, 3),
            encAsBx(OP_TFORLOOP, 0, -2),         // -> TFORCALL pc1
            encABC(OP_RETURN0, 0),
        };
        add("valid_generic_for.luac", true, {},
            "TFORPREP/TFORCALL/TFORLOOP sequence", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.constants = {WConstant::string("large-const-index")};
        m.code = {
            encABx(OP_LOADKX, 0, 0),
            encAx(OP_EXTRAARG, 0),               // Ax = constant index 0
            encABC(OP_RETURN0, 0),
        };
        add("valid_loadkx_extraarg.luac", true, {},
            "LOADKX paired with EXTRAARG carrying Ax constant", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 3;
        m.upvalues = {envUp()};
        m.constants = {WConstant::string("x")};
        m.code = {
            encABC(OP_NEWTABLE, 0, 0, 0),
            encABx(OP_LOADK, 1, 0),
            encABC(OP_SETLIST, 0, 1, 1),        // C=1 block
            encABC(OP_RETURN0, 0),
        };
        add("valid_setlist.luac", true, {}, "NEWTABLE/SETLIST block C=1",
            c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 3;
        m.upvalues = {envUp()};
        m.constants = {WConstant::string("x")};
        m.code = {
            encABC(OP_NEWTABLE, 0, 0, 0),
            encABx(OP_LOADK, 1, 0),
            encABC(OP_SETLIST, 0, 1, 0),        // C=0 -> EXTRAARG block
            encAx(OP_EXTRAARG, 1),
            encABC(OP_RETURN0, 0),
        };
        add("valid_setlist_extraarg.luac", true, {},
            "SETLIST C=0 paired with EXTRAARG block number", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.constants = {
            WConstant::nil(), WConstant::boolean(false),
            WConstant::boolean(true), WConstant::number(1.5),
            WConstant::integer(-42), WConstant::string("short"),
            WConstant::string("a-much-longer-string-value", true),
        };
        m.code = {encABC(OP_RETURN0, 0)};
        add("valid_all_constant_tags.luac", true, {},
            "VNIL/VFALSE/VTRUE/VNUMFLT/VNUMINT/VSHRSTR/VLNGSTR",
            c.serialize());
    }
    {
        WChunk c;
        c.topUpvalueCount = 1;
        c.main = buildDeepChain(8);
        c.main.upvalues = {envUp()};
        c.main.maxstacksize = 2;
        c.main.code = {encABC(OP_RETURN0, 0)};
        add("valid_deep_nesting.luac", true, {}, "8-level Proto tree",
            c.serialize());
    }

    // -----------------------------------------------------------------------
    // Header / varint tampering
    // -----------------------------------------------------------------------
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[0] = 0x1c;
        add("tamper_bad_signature.luac", false, {"BadSignature"},
            "signature magic mutated", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[4] = 0x53;
        add("tamper_bad_version.luac", false, {"BadVersion"},
            "version byte changed from 0x54", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[5] = 0x01;
        add("tamper_bad_format.luac", false, {"BadFormat"},
            "format byte changed from 0x00", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[6] ^= 0xFF;
        add("tamper_bad_luacdata.luac", false, {"BadLuacData"},
            "LUAC_DATA first byte flipped", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[12] = 3;
        add("tamper_width_instruction.luac", false,
            {"BadInstructionWidth"}, "Instruction width byte set to 3", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[13] = 4;
        add("tamper_width_integer.luac", false, {"BadIntegerWidth"},
            "Integer width byte set to 4", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[14] = 4;
        add("tamper_width_number.luac", false, {"BadNumberWidth"},
            "Number width byte set to 4", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = tamperLuacIntEndian(base.serialize());
        add("tamper_luac_int_endian.luac", false, {"BadLuacInt"},
            "LUAC_INT bytes byte-reversed (endian tamper)", b);
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b[23] ^= 0xFF;
        add("tamper_luac_num.luac", false, {"BadLuacNum"},
            "LUAC_NUM canary corrupted", b);
    }
    {
        // Truncated varint as the main Proto source length.
        ByteWriter w;
        WChunk::writeHeader(w);
        w.u8(1);  // top-level sizeupvalues
        w.rawBytes(std::vector<std::uint8_t>{0x01, 0x01});  // no terminator
        add("varint_truncated.luac", false, {"VarintTruncated"},
            "varint runs past end of buffer", w.take());
    }
    {
        // 11 continuation groups exceed the uint64 group cap.
        ByteWriter w;
        WChunk::writeHeader(w);
        w.u8(1);
        std::vector<std::uint8_t> bad(11, 0x01);
        bad[10] = 0x80;
        w.rawBytes(bad);
        add("varint_too_long.luac", false, {"VarintTooLong"},
            "varint with more than 10 seven-bit groups", w.take());
    }
    {
        // Ten groups whose accumulated value overflows uint64 on the last shift.
        ByteWriter w;
        WChunk::writeHeader(w);
        w.u8(1);
        std::vector<std::uint8_t> bad(10, 0x7F);
        bad[9] = 0x80;
        w.rawBytes(bad);
        add("varint_overflow.luac", false, {"VarintOverflow"},
            "varint value shifts beyond uint64_t", w.take());
    }

    // -----------------------------------------------------------------------
    // Rule 2 / rule 3 semantic attacks
    // -----------------------------------------------------------------------
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 4;
        m.upvalues = {envUp()};
        m.code = {encABC(OP_MOVE, 0, 200, 0), encABC(OP_RETURN0, 0)};
        add("register_oob.luac", false, {"RegisterOutOfRange"},
            "MOVE B=200 with maxstacksize=4", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 5;
        m.upvalues = {envUp()};
        m.code = {encABC(OP_MOVE, 250, 0, 0), encABC(OP_RETURN0, 0)};
        add("register_a_oob.luac", false, {"RegisterOutOfRange"},
            "MOVE A=250 with maxstacksize=5", c.serialize());
    }
    {
        WChunk c;
        c.main = minimalProto(1);
        add("stacksize_too_low.luac", false, {"BadMaxStackSize"},
            "maxstacksize=1 below minimum 2", c.serialize());
    }
    {
        WChunk c;
        c.main = minimalProto(251);
        add("stacksize_too_high.luac", false, {"BadMaxStackSize"},
            "maxstacksize=251 above maximum 250", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 3;
        m.numparams = 5;
        m.upvalues = {envUp()};
        m.code = {encABC(OP_RETURN0, 0)};
        add("numparams_oob.luac", false, {"BadNumParams"},
            "numparams=5 > maxstacksize=3", c.serialize());
    }
    {
        WChunk c;
        WProto child;
        child.maxstacksize = 2;
        child.upvalues = {WUpvalue{1, 9, 0, "stolen"}};  // idx 9 >= parent ms 5
        child.code = {encABC(OP_RETURN0, 0)};
        WProto& m = c.main;
        m.maxstacksize = 5;
        m.upvalues = {envUp()};
        m.children.push_back(std::move(child));
        m.code = {encABx(OP_CLOSURE, 0, 0), encABC(OP_RETURN0, 0)};
        add("upvalue_theft_instack1.luac", false, {"UpvalueParentIndex"},
            "child instack=1 idx=9 escapes parent register frame",
            c.serialize());
    }
    {
        WChunk c;
        WProto child;
        child.maxstacksize = 2;
        child.upvalues = {WUpvalue{0, 2, 0, "stolen"}};  // idx 2 >= parent ups 1
        child.code = {encABC(OP_RETURN0, 0)};
        WProto& m = c.main;
        m.maxstacksize = 8;
        m.upvalues = {envUp()};
        m.children.push_back(std::move(child));
        m.code = {encABx(OP_CLOSURE, 0, 0), encABC(OP_RETURN0, 0)};
        add("upvalue_theft_instack0.luac", false, {"UpvalueParentIndex"},
            "child instack=0 idx=2 steals parent upvalue slot",
            c.serialize());
    }
    {
        WChunk c;
        c.topUpvalueCount = 2;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp(), envUp()};
        m.code = {encABC(OP_RETURN0, 0)};
        add("env_upvalue_duplicate.luac", false, {"EnvUpvalueCount"},
            "main Proto declares two _ENV upvalues", c.serialize());
    }
    {
        WChunk c;
        c.topUpvalueCount = 2;  // disagrees with the single main upvalue
        c.main = minimalProto(2);
        add("top_upvalue_mismatch.luac", false, {"TopUpvalueMismatch"},
            "top-level sizeupvalues=2 != main Proto sizeupvalues=1",
            c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.code = {
            encABx(OP_CLOSURE, 0, 3),              // Bx=3, no children
            encABC(OP_RETURN0, 0),
        };
        add("closure_proto_oob.luac", false, {"ClosureProtoOutOfRange"},
            "OP_CLOSURE Bx=3 with zero child Protos", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 4;
        m.upvalues = {envUp()};
        m.code = {encSJ(OP_JMP, -100000), encABC(OP_RETURN0, 0)};
        add("jump_negative_escape.luac", false, {"JumpTargetOutOfRange"},
            "OP_JMP large negative sJ targets before code base", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 4;
        m.upvalues = {envUp()};
        m.code = {encSJ(OP_JMP, 99999), encABC(OP_RETURN0, 0)};
        add("jump_forward_oob.luac", false, {"JumpTargetOutOfRange"},
            "OP_JMP large positive sJ targets past code end", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 4;
        m.upvalues = {envUp()};
        m.code = {encAsBx(OP_FORLOOP, 0, -50), encABC(OP_RETURN0, 0)};
        add("forjump_escape.luac", false, {"JumpTargetOutOfRange"},
            "OP_FORLOOP negative sBx targets outside code", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.code = {encABC(static_cast<std::uint8_t>(100), 0, 0, 0),
                 encABC(OP_RETURN0, 0)};
        add("undefined_opcode.luac", false, {"UndefinedOpcode"},
            "OpCode 100 outside 0..82", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.code = {
            encABC(OP_MOVE, 0, 0, 0),
            encAx(OP_EXTRAARG, 0),                // orphan after MOVE
            encABC(OP_RETURN0, 0),
        };
        add("lone_extraarg.luac", false, {"LoneExtraArg"},
            "OP_EXTRAARG not attached to LOADKX/SETLIST", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.code = {encABx(OP_LOADKX, 0, 0), encABC(OP_RETURN0, 0)};
        add("missing_extraarg.luac", false, {"MissingExtraArg"},
            "OP_LOADKX without following OP_EXTRAARG", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.constants = {WConstant::string("x")};
        m.code = {
            encABx(OP_LOADKX, 0, 0),
            encAx(OP_EXTRAARG, 5),                // Ax=5 >= constants 1
            encABC(OP_RETURN0, 0),
        };
        add("extraarg_const_oob.luac", false,
            {"ExtraArgConstantOutOfRange"},
            "LOADKX EXTRAARG Ax beyond constant table", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.code = {encABC(OP_MOVE, 0, 0, 0)};
        add("missing_return_terminator.luac", false,
            {"MissingReturnTerminator"}, "code ends with MOVE, no RETURN*",
            c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.constants = {WConstant::illegalTag(0x07)};
        m.code = {encABC(OP_RETURN0, 0)};
        add("bad_constant_tag.luac", false, {"BadConstantTag"},
            "constant tag 0x07 is not a Lua 5.4 variant", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 3;
        m.upvalues = {envUp()};
        m.constants = {WConstant::integer(42)};  // used as a field key
        m.code = {
            encABC(OP_GETFIELD, 0, 1, 0),        // R0 := R1[K0] (K0 int)
            encABC(OP_RETURN1, 0),
        };
        add("field_key_not_string.luac", false, {"FieldKeyNotString"},
            "GETFIELD key constant is VNUMINT, not a string", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.code = {encABC(OP_GETUPVAL, 0, 5, 0), encABC(OP_RETURN0, 0)};
        add("upvalue_index_oob.luac", false, {"UpvalueIndexOutOfRange"},
            "GETUPVAL B=5 with one upvalue", c.serialize());
    }
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {envUp()};
        m.constants = {WConstant::string("x")};
        m.code = {encABx(OP_LOADK, 0, 5), encABC(OP_RETURN0, 0)};
        add("constant_index_oob.luac", false, {"ConstantIndexOutOfRange"},
            "LOADK Bx=5 with one constant", c.serialize());
    }
    {
        WChunk base;
        base.main = minimalProto(2);
        std::vector<std::uint8_t> b = base.serialize();
        b.insert(b.end(), {0xDE, 0xAD, 0xBE, 0xEF});
        add("trailing_dirty_bytes.luac", false, {"TrailingBytes"},
            "four dirty bytes appended after the main Proto", b);
    }
    {
        WChunk c;
        c.main = buildDeepChain(200);
        c.main.upvalues = {envUp()};
        c.main.maxstacksize = 2;
        c.main.code = {encABC(OP_RETURN0, 0)};
        add("depth_exceeded.luac", false, {"ProtoDepthLimit"},
            "200-level Proto nesting exceeds default depth 128",
            c.serialize());
    }

    return cases;
}

} // namespace lua54test
