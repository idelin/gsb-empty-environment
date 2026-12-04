// Reusable SPIR-V scenario builders: spec-conformant modules and the
// malformed bytecode classes exercised by the unit tests and CLI fixtures.
#pragma once

#include "spv_builder.hpp"

namespace spvtest {

struct CommonIds {
    std::uint32_t void_ty = 0;
    std::uint32_t bool_ty = 0;
    std::uint32_t u32 = 0;
    std::uint32_t ctrue = 0;
    std::uint32_t c0 = 0;
    std::uint32_t c1 = 0;
    std::uint32_t c2 = 0;
    std::uint32_t c3 = 0;
    std::uint32_t c5 = 0;
    std::uint32_t fn_ty = 0;
};

// Capability + memory model plus the small type/constant pool used by most
// control-flow scenarios.
inline CommonIds emitCommonPreamble(SpvBuilder& b) {
    b.emit(kOpCapability, {1});                 // OpCapability Shader
    b.emit(kOpMemoryModel, {1, 1});              // Logical / GLSL450
    CommonIds p;
    p.void_ty = b.defineIdOnly(kOpTypeVoid);
    p.bool_ty = b.defineIdOnly(kOpTypeBool);
    p.u32 = b.defineIdOnly(kOpTypeInt, {32, 0});
    p.ctrue = b.defineResult(kOpConstantTrue, p.bool_ty);
    p.c0 = b.defineResult(kOpConstant, p.u32, {0});
    p.c1 = b.defineResult(kOpConstant, p.u32, {1});
    p.c2 = b.defineResult(kOpConstant, p.u32, {2});
    p.c3 = b.defineResult(kOpConstant, p.u32, {3});
    p.c5 = b.defineResult(kOpConstant, p.u32, {5});
    p.fn_ty = b.defineIdOnly(kOpTypeFunction, {p.void_ty});
    return p;
}

// Smallest well-formed module that the checker should admit (SPIR-V 1.3).
inline void buildMinimalValid(SpvBuilder& b) {
    b.emit(kOpCapability, {1});
    b.emit(kOpMemoryModel, {1, 1});
    std::uint32_t void_ty = b.defineIdOnly(kOpTypeVoid);
    std::uint32_t fn_ty = b.defineIdOnly(kOpTypeFunction, {void_ty});
    b.defineResult(kOpFunction, void_ty, {0, fn_ty});
    b.label();
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

// Rich spec-conformant compute-like module: entry point, struct/array/vector
// access chains with in-range constant indices, a structured selection and a
// structured loop with a closing continue block. Must audit with zero issues.
inline void buildCanonicalValid(SpvBuilder& b) {
    std::uint32_t main_fn = b.allocId(); // reserved so OpEntryPoint can name it

    b.emit(kOpCapability, {1});
    b.emit(kOpMemoryModel, {1, 1});

    std::vector<std::uint32_t> entry_ops = {kModelGLSLCompute, main_fn};
    auto name_words = packString("main");
    entry_ops.insert(entry_ops.end(), name_words.begin(), name_words.end());
    b.emitWords(kOpEntryPoint, entry_ops);
    b.emit(kOpExecutionMode, {main_fn, 17 /*LocalSize*/, 1, 1, 1});

    std::uint32_t void_ty = b.defineIdOnly(kOpTypeVoid);
    std::uint32_t bool_ty = b.defineIdOnly(kOpTypeBool);
    std::uint32_t u32 = b.defineIdOnly(kOpTypeInt, {32, 0});
    std::uint32_t ctrue = b.defineResult(kOpConstantTrue, bool_ty);
    std::uint32_t c0 = b.defineResult(kOpConstant, u32, {0});
    std::uint32_t c1 = b.defineResult(kOpConstant, u32, {1});
    std::uint32_t c2 = b.defineResult(kOpConstant, u32, {2});
    std::uint32_t c3 = b.defineResult(kOpConstant, u32, {3});

    std::uint32_t struct_ty = b.defineIdOnly(kOpTypeStruct, {u32, u32});
    std::uint32_t ptr_struct =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, struct_ty});
    std::uint32_t ptr_u32 =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, u32});
    std::uint32_t array_ty = b.defineIdOnly(kOpTypeArray, {u32, c3});
    std::uint32_t ptr_array =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, array_ty});
    std::uint32_t vector_ty = b.defineIdOnly(kOpTypeVector, {u32, 4});
    std::uint32_t ptr_vector =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, vector_ty});
    std::uint32_t fn_ty = b.defineIdOnly(kOpTypeFunction, {void_ty});

    b.emit(kOpFunction, {void_ty, main_fn, 0 /*None*/, fn_ty});
    b.label(); // entry block

    std::uint32_t struct_var =
        b.defineResult(kOpVariable, ptr_struct, {kStorageFunction});
    std::uint32_t ac_struct =
        b.defineResult(kOpAccessChain, ptr_u32, {struct_var, c0});
    b.defineResult(kOpLoad, u32, {ac_struct});

    std::uint32_t array_var =
        b.defineResult(kOpVariable, ptr_array, {kStorageFunction});
    std::uint32_t ac_array =
        b.defineResult(kOpAccessChain, ptr_u32, {array_var, c1});
    b.defineResult(kOpLoad, u32, {ac_array});

    std::uint32_t vector_var =
        b.defineResult(kOpVariable, ptr_vector, {kStorageFunction});
    std::uint32_t ac_vector =
        b.defineResult(kOpAccessChain, ptr_u32, {vector_var, c2});
    b.defineResult(kOpLoad, u32, {ac_vector});

    std::uint32_t then_b = b.allocId();
    std::uint32_t else_b = b.allocId();
    std::uint32_t if_merge = b.allocId();
    b.emit(kOpSelectionMerge, {if_merge, 0 /*None*/});
    b.emit(kOpBranchConditional, {ctrue, then_b, else_b});

    b.emit(kOpLabel, {then_b});
    b.emit(kOpBranch, {if_merge});
    b.emit(kOpLabel, {else_b});
    b.emit(kOpBranch, {if_merge});

    b.emit(kOpLabel, {if_merge});
    std::uint32_t loop_header = b.allocId();
    b.emit(kOpBranch, {loop_header});

    std::uint32_t loop_body = b.allocId();
    std::uint32_t loop_continue = b.allocId();
    std::uint32_t loop_merge = b.allocId();
    b.emit(kOpLabel, {loop_header});
    b.emit(kOpLoopMerge, {loop_merge, loop_continue, 0 /*None*/});
    b.emit(kOpBranchConditional, {ctrue, loop_body, loop_merge});

    b.emit(kOpLabel, {loop_body});
    b.emit(kOpBranch, {loop_continue});
    b.emit(kOpLabel, {loop_continue});
    b.emit(kOpBranch, {loop_header});
    b.emit(kOpLabel, {loop_merge});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);

    b.finishBound();
}

// ---- malformed: framing -------------------------------------------------
inline void buildWordCountZero(SpvBuilder& b) {
    b.setBound(8);
    b.mutableWords().push_back((0u << 16) | kOpCapability); // wc == 0
}

inline void buildTruncatedInstruction(SpvBuilder& b) {
    b.setBound(8);
    // Claims 5 words for an OpCapability but supplies only the header word.
    b.mutableWords().push_back((5u << 16) | kOpCapability);
}

// ---- malformed: IDs / sections ------------------------------------------
inline void buildResultIdOutOfBound(SpvBuilder& b) {
    b.setBound(5); // result id 5 is == bound (valid ids are 0..bound-1)
    b.emit(kOpTypeVoid, {5});
}

inline void buildDuplicateResultId(SpvBuilder& b) {
    b.setBound(8);
    b.emit(kOpTypeVoid, {1});
    b.emit(kOpTypeVoid, {1});
}

inline void buildOperandIdOutOfBound(SpvBuilder& b) {
    b.setBound(10);
    b.emit(kOpBranch, {99});
}

inline void buildUndefinedReference(SpvBuilder& b) {
    b.setBound(20);
    b.emit(kOpBranch, {7}); // in range but no OpLabel %7
}

inline void buildSectionOrderViolation(SpvBuilder& b) {
    b.emit(kOpMemoryModel, {1, 1});
    b.emit(kOpCapability, {1}); // capability section must precede memory model
    b.finishBound();
}

inline void buildBadVersion(SpvBuilder& b) {
    b.emit(kOpCapability, {1});
    b.emit(kOpMemoryModel, {1, 1});
    b.finishBound();
}

inline void buildBoundTooLarge(SpvBuilder& b) {
    b.emit(kOpCapability, {1});
    b.setBound(0xFFFFFFFFu);
}

inline void buildBadSchema(SpvBuilder& b) {
    b.setBound(16);
    b.mutableWords()[4] = 1; // schema must be zero
    b.emit(kOpCapability, {1});
}

inline void buildBadMagic(SpvBuilder& b) {
    b.mutableWords()[0] = 0xDEADBEEFu;
}

// ---- malformed: type graph ---------------------------------------------
inline void buildCycleSelf(SpvBuilder& b) {
    b.setBound(8);
    b.emit(kOpTypeStruct, {1, 1}); // %1 = OpTypeStruct %1
}

inline void buildCycleStructPointer(SpvBuilder& b) {
    b.setBound(16);
    b.emit(kOpTypeStruct, {1, 2}); // %1 = OpTypeStruct %2
    b.emit(kOpTypePointer, {2, kStorageUniform, 1}); // %2 = OpTypePointer Uniform %1
}

inline void buildCycleThreeNode(SpvBuilder& b) {
    b.setBound(16);
    b.emit(kOpTypeStruct, {1, 2});
    b.emit(kOpTypeStruct, {2, 3});
    b.emit(kOpTypePointer, {3, kStorageFunction, 1});
}

// ---- malformed: control flow -------------------------------------------
inline void buildSelectionMergeNonLabel(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    std::uint32_t fn = b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    b.label();
    std::uint32_t then_b = b.allocId();
    std::uint32_t else_b = b.allocId();
    b.emit(kOpSelectionMerge, {p.void_ty, 0}); // merge target is OpTypeVoid
    b.emit(kOpBranchConditional, {p.ctrue, then_b, else_b});
    b.emit(kOpLabel, {then_b});
    b.emit(kOpReturn);
    b.emit(kOpLabel, {else_b});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
    (void)fn;
}

inline void buildSelectionMergeUndefinedTarget(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    b.label();
    std::uint32_t then_b = b.allocId();
    std::uint32_t else_b = b.allocId();
    b.emit(kOpSelectionMerge, {77, 0});
    b.emit(kOpBranchConditional, {p.ctrue, then_b, else_b});
    b.emit(kOpLabel, {then_b});
    b.emit(kOpReturn);
    b.emit(kOpLabel, {else_b});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.setBound(256);
}

inline void buildMergePlacementViolation(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    b.label();
    std::uint32_t merge_b = b.allocId();
    b.emit(kOpSelectionMerge, {merge_b, 0});
    b.emit(0, {}); // OpNop sits between merge and terminator
    b.emit(kOpBranch, {merge_b});
    b.emit(kOpLabel, {merge_b});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

inline void buildLoopValid(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    std::uint32_t header = b.label();
    std::uint32_t merge_m = b.allocId();
    std::uint32_t continue_c = b.allocId();
    std::uint32_t body_b = b.allocId();
    b.emit(kOpLoopMerge, {merge_m, continue_c, 0});
    b.emit(kOpBranchConditional, {p.ctrue, body_b, merge_m});
    b.emit(kOpLabel, {body_b});
    b.emit(kOpBranch, {continue_c});
    b.emit(kOpLabel, {continue_c});
    b.emit(kOpBranch, {header});
    b.emit(kOpLabel, {merge_m});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

inline void buildLoopBadContinue(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    std::uint32_t header = b.label();
    std::uint32_t merge_m = b.allocId();
    std::uint32_t body_b = b.allocId();
    b.emit(kOpLoopMerge, {merge_m, p.void_ty, 0}); // continue = type id
    b.emit(kOpBranchConditional, {p.ctrue, body_b, merge_m});
    b.emit(kOpLabel, {body_b});
    b.emit(kOpBranch, {header});
    b.emit(kOpLabel, {merge_m});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

inline void buildIllegalBackEdge(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    std::uint32_t entry = b.label();
    std::uint32_t block_b = b.allocId();
    b.emit(kOpBranch, {block_b});
    b.emit(kOpLabel, {block_b});
    b.emit(kOpBranch, {entry}); // back edge to a block without OpLoopMerge
    b.emit(kOpFunctionEnd);
    b.finishBound();
    (void)p;
}

inline void buildUnreachableBlock(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    b.label();
    b.emit(kOpReturn);
    std::uint32_t dead = b.allocId();
    b.emit(kOpLabel, {dead});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
    (void)p;
}

inline void buildUnreachableBackEdge(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    std::uint32_t entry = b.label();
    b.emit(kOpReturn);
    std::uint32_t dead = b.allocId();
    b.emit(kOpLabel, {dead});
    b.emit(kOpBranch, {entry});
    b.emit(kOpFunctionEnd);
    b.finishBound();
    (void)p;
}

inline void buildCrossFunctionMerge(SpvBuilder& b) {
    CommonIds p = emitCommonPreamble(b);
    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    b.label(); // func1 entry
    std::uint32_t target_m = b.allocId();
    std::uint32_t then_b = b.allocId();
    b.emit(kOpSelectionMerge, {target_m, 0});
    b.emit(kOpBranchConditional, {p.ctrue, then_b, target_m});
    b.emit(kOpLabel, {then_b});
    b.emit(kOpBranch, {target_m});
    b.emit(kOpFunctionEnd);

    b.defineResult(kOpFunction, p.void_ty, {0, p.fn_ty});
    b.emit(kOpLabel, {target_m}); // merge target lives in function 2
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

// ---- malformed: access chains ------------------------------------------
inline void buildAccessChainValid(SpvBuilder& b) {
    b.emit(kOpCapability, {1});
    b.emit(kOpMemoryModel, {1, 1});
    std::uint32_t void_ty = b.defineIdOnly(kOpTypeVoid);
    std::uint32_t u32 = b.defineIdOnly(kOpTypeInt, {32, 0});
    std::uint32_t c0 = b.defineResult(kOpConstant, u32, {0});
    std::uint32_t c1 = b.defineResult(kOpConstant, u32, {1});
    std::uint32_t c2 = b.defineResult(kOpConstant, u32, {2});
    std::uint32_t c3 = b.defineResult(kOpConstant, u32, {3});

    std::uint32_t struct_ty = b.defineIdOnly(kOpTypeStruct, {u32, u32});
    std::uint32_t ptr_struct =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, struct_ty});
    std::uint32_t ptr_u32 =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, u32});
    std::uint32_t array_ty = b.defineIdOnly(kOpTypeArray, {u32, c3});
    std::uint32_t ptr_array =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, array_ty});
    std::uint32_t vector_ty = b.defineIdOnly(kOpTypeVector, {u32, 4});
    std::uint32_t ptr_vector =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, vector_ty});
    std::uint32_t fn_ty = b.defineIdOnly(kOpTypeFunction, {void_ty});

    b.defineResult(kOpFunction, void_ty, {0, fn_ty});
    b.label();

    std::uint32_t struct_var =
        b.defineResult(kOpVariable, ptr_struct, {kStorageFunction});
    std::uint32_t ac_s =
        b.defineResult(kOpAccessChain, ptr_u32, {struct_var, c0});
    b.defineResult(kOpLoad, u32, {ac_s});

    std::uint32_t array_var =
        b.defineResult(kOpVariable, ptr_array, {kStorageFunction});
    std::uint32_t ac_a =
        b.defineResult(kOpAccessChain, ptr_u32, {array_var, c1});
    b.defineResult(kOpLoad, u32, {ac_a});

    std::uint32_t vector_var =
        b.defineResult(kOpVariable, ptr_vector, {kStorageFunction});
    std::uint32_t ac_v =
        b.defineResult(kOpAccessChain, ptr_u32, {vector_var, c2});
    b.defineResult(kOpLoad, u32, {ac_v});

    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

inline void buildAccessChainOob(SpvBuilder& b) {
    b.emit(kOpCapability, {1});
    b.emit(kOpMemoryModel, {1, 1});
    std::uint32_t void_ty = b.defineIdOnly(kOpTypeVoid);
    std::uint32_t u32 = b.defineIdOnly(kOpTypeInt, {32, 0});
    std::uint32_t c5 = b.defineResult(kOpConstant, u32, {5});
    std::uint32_t c3 = b.defineResult(kOpConstant, u32, {3});

    std::uint32_t struct_ty = b.defineIdOnly(kOpTypeStruct, {u32, u32});
    std::uint32_t ptr_struct =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, struct_ty});
    std::uint32_t ptr_u32 =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, u32});
    std::uint32_t array_ty = b.defineIdOnly(kOpTypeArray, {u32, c3});
    std::uint32_t ptr_array =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, array_ty});
    std::uint32_t vector_ty = b.defineIdOnly(kOpTypeVector, {u32, 4});
    std::uint32_t ptr_vector =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, vector_ty});
    std::uint32_t fn_ty = b.defineIdOnly(kOpTypeFunction, {void_ty});

    b.defineResult(kOpFunction, void_ty, {0, fn_ty});
    b.label();

    std::uint32_t struct_var =
        b.defineResult(kOpVariable, ptr_struct, {kStorageFunction});
    b.defineResult(kOpAccessChain, ptr_u32, {struct_var, c5}); // 5 >= 2

    std::uint32_t array_var =
        b.defineResult(kOpVariable, ptr_array, {kStorageFunction});
    b.defineResult(kOpAccessChain, ptr_u32, {array_var, c5}); // 5 >= 3

    std::uint32_t vector_var =
        b.defineResult(kOpVariable, ptr_vector, {kStorageFunction});
    b.defineResult(kOpAccessChain, ptr_u32, {vector_var, c5}); // 5 >= 4

    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

inline void buildStructDynamicIndex(SpvBuilder& b) {
    b.emit(kOpCapability, {1});
    b.emit(kOpMemoryModel, {1, 1});
    std::uint32_t void_ty = b.defineIdOnly(kOpTypeVoid);
    std::uint32_t u32 = b.defineIdOnly(kOpTypeInt, {32, 0});
    std::uint32_t struct_ty = b.defineIdOnly(kOpTypeStruct, {u32, u32});
    std::uint32_t ptr_struct =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, struct_ty});
    std::uint32_t ptr_u32 =
        b.defineIdOnly(kOpTypePointer, {kStorageFunction, u32});
    std::uint32_t fn_ty = b.defineIdOnly(kOpTypeFunction, {void_ty});

    b.defineResult(kOpFunction, void_ty, {0, fn_ty});
    std::uint32_t index_param = b.defineResult(kOpFunctionParameter, u32);
    b.label();
    std::uint32_t struct_var =
        b.defineResult(kOpVariable, ptr_struct, {kStorageFunction});
    b.defineResult(kOpAccessChain, ptr_u32, {struct_var, index_param});
    b.emit(kOpReturn);
    b.emit(kOpFunctionEnd);
    b.finishBound();
}

} // namespace spvtest
